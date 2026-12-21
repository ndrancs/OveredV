#pragma once
/* acv_jpgenc.h: Real PS3 SDK cellJpgEnc HLE for OveredV (ACV & ACVD).
 *
 * Implements the PS3 SDK cellJpgEnc PRX API (cellJpgEncQueryAttr, cellJpgEncOpen,
 * cellJpgEncOpenEx, cellJpgEncClose, cellJpgEncWaitForInput, cellJpgEncWaitForOutput,
 * cellJpgEncEncodePicture, cellJpgEncEncodePicture2, cellJpgEncGetStreamInfo,
 * cellJpgEncReset) using stb_image_write's JPEG encoder and writing the encoded
 * bitstream directly into the guest's CellJpgEncOutputParam.streamAddr buffer.
 */

#include <cstdint>

namespace acv {

/* Register all cellJpgEnc NIDs with ps3_hle_register_ctx (idempotent). */
void jpgenc_install_hle();

/* Direct C-level entrypoints exposed for unit tests and HLE dispatch. */
int32_t jpgenc_query_attr(uint32_t config_ea, uint32_t attr_ea);
int32_t jpgenc_open(uint32_t config_ea, uint32_t resource_ea, uint32_t handle_out_ea);
int32_t jpgenc_close(uint32_t handle);
int32_t jpgenc_wait_for_input(uint32_t handle, uint32_t block);
int32_t jpgenc_encode_picture(uint32_t handle, uint32_t picture_ea,
                              uint32_t encode_param_ea, uint32_t output_param_ea,
                              bool is_picture2);
int32_t jpgenc_wait_for_output(uint32_t handle, uint32_t stream_num_out_ea, uint32_t block);
int32_t jpgenc_get_stream_info(uint32_t handle, uint32_t stream_info_ea);
int32_t jpgenc_reset(uint32_t handle);

/* Reset all encoder slots (for deterministic unit tests). */
void jpgenc_reset_all_for_test();

} // namespace acv
