#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AcvUiDraw AcvUiDraw;

#define ACV_UI_FONT_W 8
#define ACV_UI_FONT_H 16

/* Lifecycle: called on the render thread inside s_overlay.frame / release. */
AcvUiDraw* acv_ui_create(void* device, void* queue, unsigned buffer_count);
void       acv_ui_destroy(AcvUiDraw* ui);

/* Begin building a 2D UI frame for target window dimensions (w x h). */
void acv_ui_begin(AcvUiDraw* ui, unsigned win_w, unsigned win_h);

/* Primitives (coordinates in window pixels, colors in 0xRRGGBBAA). */
void acv_ui_rect(AcvUiDraw* ui, float x, float y, float w, float h, uint32_t rgba);
void acv_ui_rect_grad_v(AcvUiDraw* ui, float x, float y, float w, float h,
                        uint32_t top_rgba, uint32_t bot_rgba);
void acv_ui_rect_grad_h(AcvUiDraw* ui, float x, float y, float w, float h,
                        uint32_t left_rgba, uint32_t right_rgba);
void acv_ui_tri(AcvUiDraw* ui, float x0, float y0, float x1, float y1,
                float x2, float y2, uint32_t rgba);
void acv_ui_line(AcvUiDraw* ui, float x0, float y0, float x1, float y1,
                 float thickness, uint32_t rgba);
void acv_ui_border(AcvUiDraw* ui, float x, float y, float w, float h,
                   float thickness, uint32_t rgba);
void acv_ui_text_clipped(AcvUiDraw* ui, float x, float y, float scale, float max_w,
                         uint32_t rgba, const char* text);
float acv_ui_text_width(const char* text, float scale);

/* RGBA8 texture slots (1..62; 0 is reserved for the SDF font atlas, 63 for the dynamic CJK atlas).
 * Pass slot < 0 to allocate a fresh slot, or an existing slot (1..62) to update it.
 * Returns slot id (1..62) on success, or 0 on failure. */
int  acv_ui_tex_upload_rgba8(AcvUiDraw* ui, int slot, unsigned w, unsigned h,
                             const uint8_t* rgba);
/* Bind an externally-owned D3D12 Texture2D (must stay in PIXEL_SHADER_RESOURCE
 * state during acv_ui_end_and_submit) to slot (1..63). Non-owning; caller must
 * call acv_ui_tex_free(ui, slot) or rebind before releasing d3d12_resource. */
int  acv_ui_tex_bind_external_srv(AcvUiDraw* ui, int slot, void* d3d12_resource,
                                  unsigned w, unsigned h);
/* Wait for all pending UI GPU submissions to complete (returns 1 if idle or device removed). */
int  acv_ui_wait_idle(AcvUiDraw* ui);
void acv_ui_tex_free(AcvUiDraw* ui, int slot);
void acv_ui_image(AcvUiDraw* ui, int tex_id, float x, float y, float w, float h,
                  float u0, float v0, float u1, float v1, uint32_t tint_rgba);

/* Scissor clip stack (in window pixels, intersected with parent clip). */
void acv_ui_scissor_push(AcvUiDraw* ui, int x, int y, int w, int h);
void acv_ui_scissor_pop(AcvUiDraw* ui);

/* Submit batched 2D UI draw call onto back_buffer[index] (entered & exited in PRESENT state). */
void acv_ui_end_and_submit(AcvUiDraw* ui, void* back_buffer, unsigned index,
                           unsigned win_w, unsigned win_h);

#ifdef __cplusplus
}
#endif
