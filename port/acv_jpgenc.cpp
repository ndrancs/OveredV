/* acv_jpgenc.cpp: Real PS3 SDK cellJpgEnc HLE for OveredV (ACV & ACVD).
 *
 * Required by ACVD (BLUS31194) and ACV (BLUS30516) World Mode for JPEG-encoding
 * player/team emblems and screenshots before uploading them via RegisterEmblem.
 *
 * Uses stbi_write_jpg_to_func (compiled into ps3recomp_runtime via cellPngEnc.c)
 * so zero additional third-party code or dependencies are duplicated.
 */
#include "acv_jpgenc.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

#ifndef ACV_JPGENC_UNIT_TEST
#include "ppu_context.h"
extern "C" {
void ps3_hle_register_ctx(uint32_t nid, const char* name, void (*fn)(ppu_context*));
}
#endif

extern "C" {
extern uint8_t* vm_base;
int stbi_write_jpg_to_func(void (*func)(void* context, void* data, int size),
                           void* context, int x, int y, int comp,
                           const void* data, int quality);
}

namespace acv {
namespace {

constexpr int32_t  kCellOk                  = 0;
constexpr int32_t  kErrArg                  = static_cast<int32_t>(0x80611101u);
constexpr int32_t  kErrSeq                  = static_cast<int32_t>(0x80611102u);
constexpr int32_t  kErrBusy                 = static_cast<int32_t>(0x80611103u);
constexpr int32_t  kErrFatal                = static_cast<int32_t>(0x80611106u);
constexpr int32_t  kErrOverflow             = static_cast<int32_t>(0x80611108u);

constexpr uint32_t kColorGrayscale          = 1u;
constexpr uint32_t kColorRgb                = 2u;
constexpr uint32_t kColorYCbCr              = 3u;
constexpr uint32_t kColorRgba               = 10u;
constexpr uint32_t kColorArgb               = 20u;
constexpr uint32_t kColorYCbCrAlt           = 40u;

constexpr uint32_t kLocationMemory          = 1u;
constexpr uint32_t kStreamStateSuccess      = 0u;

constexpr uint32_t kWorkMemBytes            = 64u * 1024u;
constexpr uint32_t kMaxDim                  = 8192u;
constexpr uint32_t kMaxHandles              = 16u;
constexpr uint64_t kGuestAddrLimit          = 0xE0000000ull;

struct StreamInfo {
    uint32_t state         = 0u;
    uint32_t location      = 0u;
    uint32_t file_name     = 0u;
    uint32_t stream_addr   = 0u;
    uint32_t limit_size    = 0u;
    uint32_t stream_size   = 0u;
    uint32_t processed_line = 0u;
    uint64_t user_data     = 0u;
};

struct HandleSlot {
    bool       in_use     = false;
    bool       has_stream = false;
    uint32_t   max_width  = 0u;
    uint32_t   max_height = 0u;
    StreamInfo last_stream{};
};

std::mutex g_jpgenc_mu;
std::array<HandleSlot, kMaxHandles> g_slots{};

inline bool guest_range(uint64_t ea, size_t len)
{
    return vm_base != nullptr && ea >= 0x00010000ull &&
           len <= kGuestAddrLimit && ea <= kGuestAddrLimit - len;
}

inline uint32_t be32_read(uint32_t ea)
{
    const uint8_t* p = vm_base + ea;
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
           static_cast<uint32_t>(p[3]);
}

inline uint64_t be64_read(uint32_t ea)
{
    return (static_cast<uint64_t>(be32_read(ea)) << 32) |
           static_cast<uint64_t>(be32_read(ea + 4u));
}

inline void be32_write(uint32_t ea, uint32_t v)
{
    uint8_t* p = vm_base + ea;
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[3] = static_cast<uint8_t>(v & 0xFFu);
}

inline void be64_write(uint32_t ea, uint64_t v)
{
    be32_write(ea, static_cast<uint32_t>(v >> 32));
    be32_write(ea + 4u, static_cast<uint32_t>(v & 0xFFFFFFFFu));
}

struct VecWriteCtx {
    std::vector<uint8_t>* buf;
    bool                  oom;
};

void stbi_vec_write_cb(void* ctx_ptr, void* data, int size)
{
    if (!ctx_ptr || !data || size <= 0) return;
    auto* ctx = static_cast<VecWriteCtx*>(ctx_ptr);
    if (ctx->oom) return;
    const auto* bytes = static_cast<const uint8_t*>(data);
    try {
        ctx->buf->insert(ctx->buf->end(), bytes, bytes + size);
    } catch (...) {
        ctx->oom = true;
    }
}

HandleSlot* find_slot_locked(uint32_t handle)
{
    if (handle == 0u || handle > kMaxHandles) return nullptr;
    HandleSlot& slot = g_slots[handle - 1u];
    return slot.in_use ? &slot : nullptr;
}

inline uint8_t clamp_u8(int v)
{
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

#ifndef ACV_JPGENC_UNIT_TEST
void hle_cellJpgEncQueryAttr(ppu_context* ctx)
{
    ctx->gpr[3] = static_cast<uint64_t>(static_cast<int64_t>(
        jpgenc_query_attr(static_cast<uint32_t>(ctx->gpr[3]),
                          static_cast<uint32_t>(ctx->gpr[4]))));
}

void hle_cellJpgEncOpen(ppu_context* ctx)
{
    ctx->gpr[3] = static_cast<uint64_t>(static_cast<int64_t>(
        jpgenc_open(static_cast<uint32_t>(ctx->gpr[3]),
                    static_cast<uint32_t>(ctx->gpr[4]),
                    static_cast<uint32_t>(ctx->gpr[5]))));
}

void hle_cellJpgEncOpenEx(ppu_context* ctx)
{
    /* cellJpgEncOpenEx(config, resource, resourceEx, handle_out) */
    ctx->gpr[3] = static_cast<uint64_t>(static_cast<int64_t>(
        jpgenc_open(static_cast<uint32_t>(ctx->gpr[3]),
                    static_cast<uint32_t>(ctx->gpr[4]),
                    static_cast<uint32_t>(ctx->gpr[6]))));
}

void hle_cellJpgEncClose(ppu_context* ctx)
{
    ctx->gpr[3] = static_cast<uint64_t>(static_cast<int64_t>(
        jpgenc_close(static_cast<uint32_t>(ctx->gpr[3]))));
}

void hle_cellJpgEncWaitForInput(ppu_context* ctx)
{
    ctx->gpr[3] = static_cast<uint64_t>(static_cast<int64_t>(
        jpgenc_wait_for_input(static_cast<uint32_t>(ctx->gpr[3]),
                              static_cast<uint32_t>(ctx->gpr[4]))));
}

void hle_cellJpgEncEncodePicture(ppu_context* ctx)
{
    ctx->gpr[3] = static_cast<uint64_t>(static_cast<int64_t>(
        jpgenc_encode_picture(static_cast<uint32_t>(ctx->gpr[3]),
                              static_cast<uint32_t>(ctx->gpr[4]),
                              static_cast<uint32_t>(ctx->gpr[5]),
                              static_cast<uint32_t>(ctx->gpr[6]),
                              false)));
}

void hle_cellJpgEncEncodePicture2(ppu_context* ctx)
{
    ctx->gpr[3] = static_cast<uint64_t>(static_cast<int64_t>(
        jpgenc_encode_picture(static_cast<uint32_t>(ctx->gpr[3]),
                              static_cast<uint32_t>(ctx->gpr[4]),
                              static_cast<uint32_t>(ctx->gpr[5]),
                              static_cast<uint32_t>(ctx->gpr[6]),
                              true)));
}

void hle_cellJpgEncWaitForOutput(ppu_context* ctx)
{
    ctx->gpr[3] = static_cast<uint64_t>(static_cast<int64_t>(
        jpgenc_wait_for_output(static_cast<uint32_t>(ctx->gpr[3]),
                               static_cast<uint32_t>(ctx->gpr[4]),
                               static_cast<uint32_t>(ctx->gpr[5]))));
}

void hle_cellJpgEncGetStreamInfo(ppu_context* ctx)
{
    ctx->gpr[3] = static_cast<uint64_t>(static_cast<int64_t>(
        jpgenc_get_stream_info(static_cast<uint32_t>(ctx->gpr[3]),
                               static_cast<uint32_t>(ctx->gpr[4]))));
}

void hle_cellJpgEncReset(ppu_context* ctx)
{
    ctx->gpr[3] = static_cast<uint64_t>(static_cast<int64_t>(
        jpgenc_reset(static_cast<uint32_t>(ctx->gpr[3]))));
}
#endif

} // namespace

int32_t jpgenc_query_attr(uint32_t config_ea, uint32_t attr_ea)
{
    if (!guest_range(config_ea, 0x10u) || !guest_range(attr_ea, 0x0Cu)) {
        return kErrArg;
    }
    const uint32_t max_w = be32_read(config_ea + 0x00u);
    const uint32_t max_h = be32_read(config_ea + 0x04u);
    if (max_w == 0u || max_h == 0u || max_w > kMaxDim || max_h > kMaxDim) {
        return kErrArg;
    }
    /* CellJpgEncAttr: +0x00 memSize, +0x04 cmdQueueDepth, +0x08 version */
    be32_write(attr_ea + 0x00u, kWorkMemBytes);
    be32_write(attr_ea + 0x04u, 1u);
    be32_write(attr_ea + 0x08u, 0x00010000u);
    return kCellOk;
}

int32_t jpgenc_open(uint32_t config_ea, uint32_t resource_ea, uint32_t handle_out_ea)
{
    if (!guest_range(config_ea, 0x10u) ||
        !guest_range(resource_ea, 0x10u) ||
        !guest_range(handle_out_ea, 4u)) {
        return kErrArg;
    }
    const uint32_t max_w = be32_read(config_ea + 0x00u);
    const uint32_t max_h = be32_read(config_ea + 0x04u);
    if (max_w == 0u || max_h == 0u || max_w > kMaxDim || max_h > kMaxDim) {
        return kErrArg;
    }

    std::lock_guard<std::mutex> lock(g_jpgenc_mu);
    for (uint32_t i = 0u; i < kMaxHandles; ++i) {
        if (!g_slots[i].in_use) {
            g_slots[i] = HandleSlot{};
            g_slots[i].in_use     = true;
            g_slots[i].max_width  = max_w;
            g_slots[i].max_height = max_h;
            be32_write(handle_out_ea, i + 1u);
            return kCellOk;
        }
    }
    return kErrBusy;
}

int32_t jpgenc_close(uint32_t handle)
{
    std::lock_guard<std::mutex> lock(g_jpgenc_mu);
    HandleSlot* slot = find_slot_locked(handle);
    if (!slot) return kErrArg;
    *slot = HandleSlot{};
    return kCellOk;
}

int32_t jpgenc_wait_for_input(uint32_t handle, uint32_t /*block*/)
{
    std::lock_guard<std::mutex> lock(g_jpgenc_mu);
    return find_slot_locked(handle) ? kCellOk : kErrArg;
}

int32_t jpgenc_encode_picture(uint32_t handle, uint32_t picture_ea,
                              uint32_t encode_param_ea, uint32_t output_param_ea,
                              bool is_picture2)
{
    const size_t pic_sz = is_picture2 ? 0x20u : 0x18u;
    if (!guest_range(picture_ea, pic_sz) ||
        !guest_range(encode_param_ea, 0x18u) ||
        !guest_range(output_param_ea, 0x10u)) {
        return kErrArg;
    }

    const uint32_t width = be32_read(picture_ea + 0x00u);
    const uint32_t height = be32_read(picture_ea + 0x04u);
    uint32_t pitch = 0u;
    uint32_t color_space = 0u;
    uint32_t picture_addr = 0u;
    uint64_t user_data = 0u;

    if (is_picture2) {
        pitch        = be32_read(picture_ea + 0x08u);
        color_space  = be32_read(picture_ea + 0x0Cu);
        picture_addr = be32_read(picture_ea + 0x10u);
        user_data    = be64_read(picture_ea + 0x18u);
    } else {
        color_space  = be32_read(picture_ea + 0x08u);
        picture_addr = be32_read(picture_ea + 0x0Cu);
        user_data    = be64_read(picture_ea + 0x10u);
    }

    uint32_t quality = be32_read(encode_param_ea + 0x10u);
    if (quality == 0u) quality = 80u;
    if (quality > 100u) quality = 100u;

    const uint32_t location    = be32_read(output_param_ea + 0x00u);
    const uint32_t file_name   = be32_read(output_param_ea + 0x04u);
    const uint32_t stream_addr = be32_read(output_param_ea + 0x08u);
    const uint32_t limit_size  = be32_read(output_param_ea + 0x0Cu);

    if (width == 0u || height == 0u || width > kMaxDim || height > kMaxDim) {
        return kErrArg;
    }
    if (location != kLocationMemory || limit_size == 0u ||
        !guest_range(stream_addr, limit_size)) {
        return kErrArg;
    }

    uint32_t src_bpp = 0u;
    int      dst_ch  = 3;
    switch (color_space) {
        case kColorGrayscale: src_bpp = 1u; dst_ch = 1; break;
        case kColorRgb:       src_bpp = 3u; dst_ch = 3; break;
        case kColorYCbCr:
        case kColorYCbCrAlt:  src_bpp = 3u; dst_ch = 3; break;
        case kColorRgba:
        case kColorArgb:      src_bpp = 4u; dst_ch = 3; break;
        default:              return kErrArg;
    }

    const uint64_t min_row = static_cast<uint64_t>(width) * src_bpp;
    if (pitch == 0u) {
        pitch = static_cast<uint32_t>(min_row);
    }
    if (static_cast<uint64_t>(pitch) < min_row) {
        return kErrArg;
    }
    const uint64_t src_total = static_cast<uint64_t>(pitch) * height;
    if (src_total > kGuestAddrLimit || !guest_range(picture_addr, static_cast<size_t>(src_total))) {
        return kErrArg;
    }

    {
        std::lock_guard<std::mutex> lock(g_jpgenc_mu);
        if (!find_slot_locked(handle)) return kErrArg;
    }

    std::vector<uint8_t> packed(static_cast<size_t>(width) * height * static_cast<size_t>(dst_ch));
    const uint8_t* src_base = vm_base + picture_addr;

    for (uint32_t y = 0u; y < height; ++y) {
        const uint8_t* row = src_base + static_cast<size_t>(y) * pitch;
        uint8_t* dst = packed.data() + static_cast<size_t>(y) * width * static_cast<size_t>(dst_ch);
        if (color_space == kColorGrayscale) {
            std::memcpy(dst, row, width);
        } else if (color_space == kColorRgb) {
            std::memcpy(dst, row, static_cast<size_t>(width) * 3u);
        } else if (color_space == kColorArgb) {
            for (uint32_t x = 0u; x < width; ++x) {
                dst[x * 3u + 0u] = row[x * 4u + 1u];
                dst[x * 3u + 1u] = row[x * 4u + 2u];
                dst[x * 3u + 2u] = row[x * 4u + 3u];
            }
        } else if (color_space == kColorRgba) {
            for (uint32_t x = 0u; x < width; ++x) {
                dst[x * 3u + 0u] = row[x * 4u + 0u];
                dst[x * 3u + 1u] = row[x * 4u + 1u];
                dst[x * 3u + 2u] = row[x * 4u + 2u];
            }
        } else {
            /* YCbCr -> RGB (BT.601 full-range JPEG conversion). */
            for (uint32_t x = 0u; x < width; ++x) {
                const int yy = static_cast<int>(row[x * 3u + 0u]);
                const int cb = static_cast<int>(row[x * 3u + 1u]) - 128;
                const int cr = static_cast<int>(row[x * 3u + 2u]) - 128;
                dst[x * 3u + 0u] = clamp_u8(yy + ((359 * cr) >> 8));
                dst[x * 3u + 1u] = clamp_u8(yy - ((88 * cb + 183 * cr) >> 8));
                dst[x * 3u + 2u] = clamp_u8(yy + ((454 * cb) >> 8));
            }
        }
    }

    /* Encode with stb_image_write; if the requested quality exceeds the caller's
     * destination buffer limit, step quality down gracefully before failing. */
    std::vector<uint8_t> jpeg;
    jpeg.reserve(std::min<size_t>(limit_size, 32768u));
    int try_qualities[5] = {
        static_cast<int>(quality),
        std::min<int>(static_cast<int>(quality), 60),
        std::min<int>(static_cast<int>(quality), 40),
        std::min<int>(static_cast<int>(quality), 20),
        10,
    };

    bool encoded = false;
    int last_q = -1;
    for (int q : try_qualities) {
        if (q == last_q) continue;
        last_q = q;
        jpeg.clear();
        VecWriteCtx wctx{&jpeg, false};
        const int ok = stbi_write_jpg_to_func(stbi_vec_write_cb, &wctx,
                                              static_cast<int>(width),
                                              static_cast<int>(height),
                                              dst_ch, packed.data(), q);
        if (!ok || wctx.oom || jpeg.empty()) {
            return kErrFatal;
        }
        if (jpeg.size() <= limit_size) {
            encoded = true;
            break;
        }
    }
    if (!encoded) {
        return kErrOverflow;
    }

    std::memcpy(vm_base + stream_addr, jpeg.data(), jpeg.size());

    std::lock_guard<std::mutex> lock(g_jpgenc_mu);
    HandleSlot* slot = find_slot_locked(handle);
    if (!slot) return kErrSeq;
    slot->has_stream                 = true;
    slot->last_stream.state          = kStreamStateSuccess;
    slot->last_stream.location       = location;
    slot->last_stream.file_name      = file_name;
    slot->last_stream.stream_addr    = stream_addr;
    slot->last_stream.limit_size     = limit_size;
    slot->last_stream.stream_size    = static_cast<uint32_t>(jpeg.size());
    slot->last_stream.processed_line = height;
    slot->last_stream.user_data      = user_data;

    return kCellOk;
}

int32_t jpgenc_wait_for_output(uint32_t handle, uint32_t stream_num_out_ea, uint32_t /*block*/)
{
    std::lock_guard<std::mutex> lock(g_jpgenc_mu);
    HandleSlot* slot = find_slot_locked(handle);
    if (!slot) return kErrArg;
    if (stream_num_out_ea != 0u) {
        if (!guest_range(stream_num_out_ea, 4u)) return kErrArg;
        be32_write(stream_num_out_ea, slot->has_stream ? 1u : 0u);
    }
    return kCellOk;
}

int32_t jpgenc_get_stream_info(uint32_t handle, uint32_t stream_info_ea)
{
    if (!guest_range(stream_info_ea, 0x28u)) {
        return kErrArg;
    }
    std::lock_guard<std::mutex> lock(g_jpgenc_mu);
    HandleSlot* slot = find_slot_locked(handle);
    if (!slot || !slot->has_stream) return kErrSeq;

    const StreamInfo& s = slot->last_stream;
    be32_write(stream_info_ea + 0x00u, s.state);
    be32_write(stream_info_ea + 0x04u, s.location);
    be32_write(stream_info_ea + 0x08u, s.file_name);
    be32_write(stream_info_ea + 0x0Cu, s.stream_addr);
    be32_write(stream_info_ea + 0x10u, s.limit_size);
    be32_write(stream_info_ea + 0x14u, s.stream_size);
    be32_write(stream_info_ea + 0x18u, s.processed_line);
    be32_write(stream_info_ea + 0x1Cu, 0u);
    be64_write(stream_info_ea + 0x20u, s.user_data);
    slot->has_stream = false;
    return kCellOk;
}

int32_t jpgenc_reset(uint32_t handle)
{
    std::lock_guard<std::mutex> lock(g_jpgenc_mu);
    HandleSlot* slot = find_slot_locked(handle);
    if (!slot) return kErrArg;
    slot->has_stream  = false;
    slot->last_stream = StreamInfo{};
    return kCellOk;
}

void jpgenc_reset_all_for_test()
{
    std::lock_guard<std::mutex> lock(g_jpgenc_mu);
    g_slots.fill(HandleSlot{});
}

void jpgenc_install_hle()
{
#ifndef ACV_JPGENC_UNIT_TEST
    static bool s_installed = false;
    if (s_installed) return;
    s_installed = true;

    /* Exact PS3 SDK cellJpgEnc PRX NIDs. Registered via ps3_hle_register_ctx so
     * they take precedence over any generic stub table entry. */
    ps3_hle_register_ctx(0x12D9B6C5u, "cellJpgEncQueryAttr",      hle_cellJpgEncQueryAttr);
    ps3_hle_register_ctx(0xA4BFAE51u, "cellJpgEncOpen",           hle_cellJpgEncOpen);
    ps3_hle_register_ctx(0x6F2D371Cu, "cellJpgEncOpenEx",         hle_cellJpgEncOpenEx);
    ps3_hle_register_ctx(0x969FC5F7u, "cellJpgEncClose",          hle_cellJpgEncClose);
    ps3_hle_register_ctx(0x2AE79BE8u, "cellJpgEncWaitForInput",   hle_cellJpgEncWaitForInput);
    ps3_hle_register_ctx(0xA9E81214u, "cellJpgEncEncodePicture",  hle_cellJpgEncEncodePicture);
    ps3_hle_register_ctx(0x636DC89Eu, "cellJpgEncEncodePicture2", hle_cellJpgEncEncodePicture2);
    ps3_hle_register_ctx(0x9B4E3A74u, "cellJpgEncWaitForOutput",  hle_cellJpgEncWaitForOutput);
    ps3_hle_register_ctx(0x4262E880u, "cellJpgEncGetStreamInfo",  hle_cellJpgEncGetStreamInfo);
    ps3_hle_register_ctx(0x0CF2B78Bu, "cellJpgEncReset",          hle_cellJpgEncReset);
#endif
}

} // namespace acv
