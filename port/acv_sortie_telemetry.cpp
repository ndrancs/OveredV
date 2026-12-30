/*
 * OveredV Sortie Telemetry Exporter & Simulation Determinism Spike (#59)
 */

#include "acv_sortie_telemetry.h"
#include "overed_title.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>

namespace acv {
namespace {

constexpr char     kMagic[4]          = { 'O', 'V', 'R', 'P' };
constexpr uint8_t  kChunkSessionHdr   = 0x01u;
constexpr uint8_t  kChunkKeyframe     = 0x02u;
constexpr uint8_t  kChunkDelta        = 0x03u;
constexpr size_t   kChunkHeaderBytes  = 12u; /* type:1, flags:1, rsv:2, tick:4, payload_len:4 */
constexpr size_t   kChunkCrcBytes     = 4u;
constexpr size_t   kMaxChunkPayload   = 65536u;
constexpr size_t   kMaxTagBytes       = 31u;

/* Tick delta bitmask flags */
constexpr uint16_t kDeltaScene        = 1u << 0;
constexpr uint16_t kDeltaPadButtons   = 1u << 1;
constexpr uint16_t kDeltaSticks       = 1u << 2;
constexpr uint16_t kDeltaCamPresent   = 1u << 3;
constexpr uint16_t kDeltaCamPos       = 1u << 4;
constexpr uint16_t kDeltaCamLens      = 1u << 5;
constexpr uint16_t kDeltaEvents       = 1u << 6;

/* Per-entity delta bitmask flags */
constexpr uint8_t  kEntDeltaMeta      = 1u << 0; /* kind, team_id, state_flags */
constexpr uint8_t  kEntDeltaPos       = 1u << 1;
constexpr uint8_t  kEntDeltaVel       = 1u << 2;
constexpr uint8_t  kEntDeltaAngles    = 1u << 3;
constexpr uint8_t  kEntDeltaVitals    = 1u << 4; /* ap, en */

uint32_t crc32_ieee(std::span<const uint8_t> data, uint32_t crc = 0u)
{
    crc = ~crc;
    for (uint8_t v : data) {
        crc ^= v;
        for (int i = 0; i < 8; ++i) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

uint32_t f32_bits(float v)
{
    return std::bit_cast<uint32_t>(v);
}

float bits_f32(uint32_t b)
{
    return std::bit_cast<float>(b);
}

float clean_json_f32(float v)
{
    return std::isfinite(v) ? v : 0.0f;
}

void put_u16_le(std::vector<uint8_t>& out, uint16_t v)
{
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

void put_u32_le(std::vector<uint8_t>& out, uint32_t v)
{
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFFu));
    }
}

void put_u64_le(std::vector<uint8_t>& out, uint64_t v)
{
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFFull));
    }
}

void put_f32_le(std::vector<uint8_t>& out, float v)
{
    put_u32_le(out, f32_bits(v));
}

void put_short_str(std::vector<uint8_t>& out, const std::string& s)
{
    const size_t n = std::min(s.size(), kMaxTagBytes);
    out.push_back(static_cast<uint8_t>(n));
    out.insert(out.end(), s.begin(), s.begin() + static_cast<ptrdiff_t>(n));
}

struct ByteReader {
    const uint8_t* ptr = nullptr;
    size_t         len = 0u;
    size_t         pos = 0u;

    bool need(size_t n) const { return n <= (len - pos); }

    bool u8(uint8_t& out)
    {
        if (!need(1u)) return false;
        out = ptr[pos++];
        return true;
    }

    bool i8(int8_t& out)
    {
        uint8_t b = 0u;
        if (!u8(b)) return false;
        out = static_cast<int8_t>(b);
        return true;
    }

    bool u16(uint16_t& out)
    {
        if (!need(2u)) return false;
        out = static_cast<uint16_t>(ptr[pos] | (static_cast<uint16_t>(ptr[pos + 1u]) << 8));
        pos += 2u;
        return true;
    }

    bool u32(uint32_t& out)
    {
        if (!need(4u)) return false;
        out = static_cast<uint32_t>(ptr[pos]) |
              (static_cast<uint32_t>(ptr[pos + 1u]) << 8) |
              (static_cast<uint32_t>(ptr[pos + 2u]) << 16) |
              (static_cast<uint32_t>(ptr[pos + 3u]) << 24);
        pos += 4u;
        return true;
    }

    bool u64(uint64_t& out)
    {
        uint32_t lo = 0u, hi = 0u;
        if (!u32(lo) || !u32(hi)) return false;
        out = static_cast<uint64_t>(lo) | (static_cast<uint64_t>(hi) << 32);
        return true;
    }

    bool f32(float& out)
    {
        uint32_t b = 0u;
        if (!u32(b)) return false;
        out = bits_f32(b);
        return std::isfinite(out);
    }

    bool short_str(std::string& out)
    {
        uint8_t n = 0u;
        if (!u8(n) || n > kMaxTagBytes || !need(n)) return false;
        out.assign(reinterpret_cast<const char*>(ptr + pos), n);
        pos += n;
        return true;
    }
};

void append_chunk(std::vector<uint8_t>& stream,
                  uint8_t chunk_type,
                  uint8_t flags,
                  uint32_t tick_index,
                  std::span<const uint8_t> payload)
{
    const size_t start = stream.size();
    stream.push_back(chunk_type);
    stream.push_back(flags);
    put_u16_le(stream, 0u);
    put_u32_le(stream, tick_index);
    put_u32_le(stream, static_cast<uint32_t>(payload.size()));
    stream.insert(stream.end(), payload.begin(), payload.end());
    const uint32_t crc = crc32_ieee(
        std::span<const uint8_t>(stream.data() + start, kChunkHeaderBytes + payload.size()));
    put_u32_le(stream, crc);
}

bool serialize_session_payload(const SortieSessionMeta& m,
                               std::vector<uint8_t>& out,
                               std::string* err)
{
    if (m.keyframe_interval == 0u || m.keyframe_interval > 3600u) {
        if (err) *err = "keyframe_interval must be 1..3600";
        return false;
    }
    if (static_cast<uint8_t>(m.title) > 1u || static_cast<uint8_t>(m.mode) > 3u) {
        if (err) *err = "Invalid SortieTitleId or SortieSessionMode";
        return false;
    }
    out.clear();
    out.push_back(static_cast<uint8_t>(m.title));
    out.push_back(static_cast<uint8_t>(m.mode));
    put_u16_le(out, 0u);
    put_u32_le(out, m.target_vblank_mhz);
    put_u32_le(out, m.keyframe_interval);
    put_u64_le(out, m.start_unix_sec);
    put_short_str(out, m.sku_serial);
    put_short_str(out, m.sku_version);
    put_short_str(out, m.pilot_tag);
    put_short_str(out, m.scene_tag);
    return true;
}

bool parse_session_payload(std::span<const uint8_t> payload,
                           SortieSessionMeta* out,
                           std::string* err)
{
    ByteReader r{ payload.data(), payload.size(), 0u };
    uint8_t title_u8 = 0u, mode_u8 = 0u;
    uint16_t rsv = 0u;
    SortieSessionMeta m{};
    if (!r.u8(title_u8) || !r.u8(mode_u8) || !r.u16(rsv) ||
        !r.u32(m.target_vblank_mhz) || !r.u32(m.keyframe_interval) ||
        !r.u64(m.start_unix_sec) ||
        !r.short_str(m.sku_serial) || !r.short_str(m.sku_version) ||
        !r.short_str(m.pilot_tag) || !r.short_str(m.scene_tag) ||
        r.pos != r.len) {
        if (err) *err = "Malformed OVRP session header chunk";
        return false;
    }
    if (title_u8 > 1u || mode_u8 > 3u || m.keyframe_interval == 0u || m.keyframe_interval > 3600u) {
        if (err) *err = "Out-of-range OVRP session metadata";
        return false;
    }
    m.title = static_cast<SortieTitleId>(title_u8);
    m.mode  = static_cast<SortieSessionMode>(mode_u8);
    *out    = std::move(m);
    return true;
}

bool validate_tick(const SortieTelemetryTick& t, std::string* err)
{
    if (!std::isfinite(t.dt_sec) || t.dt_sec <= 0.0f || t.dt_sec > 5.0f) {
        if (err) *err = "Invalid tick dt_sec";
        return false;
    }
    if (t.has_camera) {
        if (!std::isfinite(t.cam_pos[0]) || !std::isfinite(t.cam_pos[1]) ||
            !std::isfinite(t.cam_pos[2]) || !std::isfinite(t.cam_fov_deg) ||
            !std::isfinite(t.cam_aspect)) {
            if (err) *err = "Non-finite camera float in telemetry tick";
            return false;
        }
    }
    if (t.entities.size() > kMaxSortieEntities) {
        if (err) *err = "Telemetry tick exceeds kMaxSortieEntities";
        return false;
    }
    if (t.events.size() > kMaxSortieEventsPerTick) {
        if (err) *err = "Telemetry tick exceeds kMaxSortieEventsPerTick";
        return false;
    }
    for (const auto& e : t.entities) {
        if (static_cast<uint8_t>(e.kind) > 3u ||
            !std::isfinite(e.pos[0]) || !std::isfinite(e.pos[1]) || !std::isfinite(e.pos[2]) ||
            !std::isfinite(e.vel[0]) || !std::isfinite(e.vel[1]) || !std::isfinite(e.vel[2]) ||
            !std::isfinite(e.yaw_rad) || !std::isfinite(e.pitch_rad) || !std::isfinite(e.en)) {
            if (err) *err = "Invalid or non-finite entity transform in telemetry tick";
            return false;
        }
    }
    for (const auto& ev : t.events) {
        if (static_cast<uint8_t>(ev.kind) > 6u || !std::isfinite(ev.value_f32)) {
            if (err) *err = "Invalid combat event in telemetry tick";
            return false;
        }
    }
    return true;
}

void write_events(std::vector<uint8_t>& out, std::span<const SortieCombatEvent> events)
{
    out.push_back(static_cast<uint8_t>(events.size()));
    for (const auto& ev : events) {
        out.push_back(static_cast<uint8_t>(ev.kind));
        put_u32_le(out, ev.actor_id);
        put_u32_le(out, ev.target_id);
        put_u32_le(out, ev.param_u32);
        put_f32_le(out, ev.value_f32);
    }
}

bool read_events(ByteReader& r, std::vector<SortieCombatEvent>& out)
{
    uint8_t count = 0u;
    if (!r.u8(count) || count > kMaxSortieEventsPerTick) return false;
    out.clear();
    out.reserve(count);
    for (uint8_t i = 0u; i < count; ++i) {
        uint8_t kind_u8 = 0u;
        SortieCombatEvent ev{};
        if (!r.u8(kind_u8) || kind_u8 > 6u ||
            !r.u32(ev.actor_id) || !r.u32(ev.target_id) ||
            !r.u32(ev.param_u32) || !r.f32(ev.value_f32)) {
            return false;
        }
        ev.kind = static_cast<SortieEventKind>(kind_u8);
        out.push_back(ev);
    }
    return true;
}

void serialize_keyframe_payload(const SortieTelemetryTick& t, std::vector<uint8_t>& out)
{
    out.clear();
    put_u64_le(out, t.flip_gen);
    put_u64_le(out, t.mono_us);
    put_f32_le(out, t.dt_sec);
    put_u32_le(out, t.scene_vtable);
    put_u16_le(out, t.pad_buttons);
    out.push_back(static_cast<uint8_t>(t.stick_lx));
    out.push_back(static_cast<uint8_t>(t.stick_ly));
    out.push_back(static_cast<uint8_t>(t.stick_rx));
    out.push_back(static_cast<uint8_t>(t.stick_ry));
    out.push_back(t.has_camera ? 1u : 0u);
    if (t.has_camera) {
        put_f32_le(out, t.cam_pos[0]);
        put_f32_le(out, t.cam_pos[1]);
        put_f32_le(out, t.cam_pos[2]);
        put_f32_le(out, t.cam_fov_deg);
        put_f32_le(out, t.cam_aspect);
    }
    out.push_back(static_cast<uint8_t>(t.entities.size()));
    for (const auto& e : t.entities) {
        put_u32_le(out, e.entity_id);
        out.push_back(static_cast<uint8_t>(e.kind));
        out.push_back(e.team_id);
        put_u16_le(out, e.state_flags);
        put_f32_le(out, e.pos[0]);
        put_f32_le(out, e.pos[1]);
        put_f32_le(out, e.pos[2]);
        put_f32_le(out, e.vel[0]);
        put_f32_le(out, e.vel[1]);
        put_f32_le(out, e.vel[2]);
        put_f32_le(out, e.yaw_rad);
        put_f32_le(out, e.pitch_rad);
        put_u32_le(out, static_cast<uint32_t>(e.ap));
        put_f32_le(out, e.en);
    }
    write_events(out, t.events);
}

bool parse_keyframe_payload(uint32_t tick_index,
                            std::span<const uint8_t> payload,
                            SortieTelemetryTick* out,
                            std::string* err)
{
    ByteReader r{ payload.data(), payload.size(), 0u };
    SortieTelemetryTick t{};
    t.tick_index = tick_index;
    uint8_t has_cam = 0u, ent_count = 0u;
    if (!r.u64(t.flip_gen) || !r.u64(t.mono_us) || !r.f32(t.dt_sec) ||
        !r.u32(t.scene_vtable) || !r.u16(t.pad_buttons) ||
        !r.i8(t.stick_lx) || !r.i8(t.stick_ly) ||
        !r.i8(t.stick_rx) || !r.i8(t.stick_ry) ||
        !r.u8(has_cam) || has_cam > 1u) {
        if (err) *err = "Truncated or invalid OVRP keyframe header";
        return false;
    }
    if (t.dt_sec <= 0.0f || t.dt_sec > 5.0f) {
        if (err) *err = "Out-of-range dt_sec in OVRP keyframe";
        return false;
    }
    t.has_camera = (has_cam != 0u);
    if (t.has_camera) {
        if (!r.f32(t.cam_pos[0]) || !r.f32(t.cam_pos[1]) || !r.f32(t.cam_pos[2]) ||
            !r.f32(t.cam_fov_deg) || !r.f32(t.cam_aspect)) {
            if (err) *err = "Malformed camera fields in OVRP keyframe";
            return false;
        }
    }
    if (!r.u8(ent_count) || ent_count > kMaxSortieEntities) {
        if (err) *err = "Invalid entity count in OVRP keyframe";
        return false;
    }
    t.entities.reserve(ent_count);
    for (uint8_t i = 0u; i < ent_count; ++i) {
        SortieEntityTransform e{};
        uint8_t kind_u8 = 0u;
        uint32_t ap_u32 = 0u;
        if (!r.u32(e.entity_id) || !r.u8(kind_u8) || kind_u8 > 3u ||
            !r.u8(e.team_id) || !r.u16(e.state_flags) ||
            !r.f32(e.pos[0]) || !r.f32(e.pos[1]) || !r.f32(e.pos[2]) ||
            !r.f32(e.vel[0]) || !r.f32(e.vel[1]) || !r.f32(e.vel[2]) ||
            !r.f32(e.yaw_rad) || !r.f32(e.pitch_rad) ||
            !r.u32(ap_u32) || !r.f32(e.en)) {
            if (err) *err = "Malformed entity record in OVRP keyframe";
            return false;
        }
        e.kind = static_cast<SortieEntityKind>(kind_u8);
        e.ap   = static_cast<int32_t>(ap_u32);
        t.entities.push_back(e);
    }
    if (!read_events(r, t.events) || r.pos != r.len) {
        if (err) *err = "Malformed combat events or trailing bytes in OVRP keyframe";
        return false;
    }
    *out = std::move(t);
    return true;
}

bool can_encode_as_delta(const SortieTelemetryTick& prev, const SortieTelemetryTick& cur)
{
    if (prev.entities.size() != cur.entities.size()) return false;
    for (size_t i = 0; i < cur.entities.size(); ++i) {
        if (prev.entities[i].entity_id != cur.entities[i].entity_id) return false;
    }
    return true;
}

void serialize_delta_payload(const SortieTelemetryTick& prev,
                             const SortieTelemetryTick& cur,
                             std::vector<uint8_t>& out)
{
    out.clear();
    put_u64_le(out, cur.flip_gen);
    put_u64_le(out, cur.mono_us);
    put_f32_le(out, cur.dt_sec);

    uint16_t mask = 0u;
    if (cur.scene_vtable != prev.scene_vtable) mask |= kDeltaScene;
    if (cur.pad_buttons != prev.pad_buttons) mask |= kDeltaPadButtons;
    if (cur.stick_lx != prev.stick_lx || cur.stick_ly != prev.stick_ly ||
        cur.stick_rx != prev.stick_rx || cur.stick_ry != prev.stick_ry) {
        mask |= kDeltaSticks;
    }
    if (cur.has_camera != prev.has_camera) mask |= kDeltaCamPresent;
    if (cur.has_camera) {
        if (!prev.has_camera ||
            f32_bits(cur.cam_pos[0]) != f32_bits(prev.cam_pos[0]) ||
            f32_bits(cur.cam_pos[1]) != f32_bits(prev.cam_pos[1]) ||
            f32_bits(cur.cam_pos[2]) != f32_bits(prev.cam_pos[2])) {
            mask |= kDeltaCamPos;
        }
        if (!prev.has_camera ||
            f32_bits(cur.cam_fov_deg) != f32_bits(prev.cam_fov_deg) ||
            f32_bits(cur.cam_aspect) != f32_bits(prev.cam_aspect)) {
            mask |= kDeltaCamLens;
        }
    }
    if (!cur.events.empty()) mask |= kDeltaEvents;

    put_u16_le(out, mask);
    if (mask & kDeltaScene) put_u32_le(out, cur.scene_vtable);
    if (mask & kDeltaPadButtons) put_u16_le(out, cur.pad_buttons);
    if (mask & kDeltaSticks) {
        out.push_back(static_cast<uint8_t>(cur.stick_lx));
        out.push_back(static_cast<uint8_t>(cur.stick_ly));
        out.push_back(static_cast<uint8_t>(cur.stick_rx));
        out.push_back(static_cast<uint8_t>(cur.stick_ry));
    }
    if (mask & kDeltaCamPresent) out.push_back(cur.has_camera ? 1u : 0u);
    if (mask & kDeltaCamPos) {
        put_f32_le(out, cur.cam_pos[0]);
        put_f32_le(out, cur.cam_pos[1]);
        put_f32_le(out, cur.cam_pos[2]);
    }
    if (mask & kDeltaCamLens) {
        put_f32_le(out, cur.cam_fov_deg);
        put_f32_le(out, cur.cam_aspect);
    }

    for (size_t i = 0; i < cur.entities.size(); ++i) {
        const auto& pe = prev.entities[i];
        const auto& ce = cur.entities[i];
        uint8_t em = 0u;
        if (ce.kind != pe.kind || ce.team_id != pe.team_id || ce.state_flags != pe.state_flags) {
            em |= kEntDeltaMeta;
        }
        if (f32_bits(ce.pos[0]) != f32_bits(pe.pos[0]) ||
            f32_bits(ce.pos[1]) != f32_bits(pe.pos[1]) ||
            f32_bits(ce.pos[2]) != f32_bits(pe.pos[2])) {
            em |= kEntDeltaPos;
        }
        if (f32_bits(ce.vel[0]) != f32_bits(pe.vel[0]) ||
            f32_bits(ce.vel[1]) != f32_bits(pe.vel[1]) ||
            f32_bits(ce.vel[2]) != f32_bits(pe.vel[2])) {
            em |= kEntDeltaVel;
        }
        if (f32_bits(ce.yaw_rad) != f32_bits(pe.yaw_rad) ||
            f32_bits(ce.pitch_rad) != f32_bits(pe.pitch_rad)) {
            em |= kEntDeltaAngles;
        }
        if (ce.ap != pe.ap || f32_bits(ce.en) != f32_bits(pe.en)) {
            em |= kEntDeltaVitals;
        }
        out.push_back(em);
        if (em & kEntDeltaMeta) {
            out.push_back(static_cast<uint8_t>(ce.kind));
            out.push_back(ce.team_id);
            put_u16_le(out, ce.state_flags);
        }
        if (em & kEntDeltaPos) {
            put_f32_le(out, ce.pos[0]);
            put_f32_le(out, ce.pos[1]);
            put_f32_le(out, ce.pos[2]);
        }
        if (em & kEntDeltaVel) {
            put_f32_le(out, ce.vel[0]);
            put_f32_le(out, ce.vel[1]);
            put_f32_le(out, ce.vel[2]);
        }
        if (em & kEntDeltaAngles) {
            put_f32_le(out, ce.yaw_rad);
            put_f32_le(out, ce.pitch_rad);
        }
        if (em & kEntDeltaVitals) {
            put_u32_le(out, static_cast<uint32_t>(ce.ap));
            put_f32_le(out, ce.en);
        }
    }

    if (mask & kDeltaEvents) {
        write_events(out, cur.events);
    }
}

bool apply_delta_payload(uint32_t tick_index,
                         const SortieTelemetryTick& prev,
                         std::span<const uint8_t> payload,
                         SortieTelemetryTick* out,
                         std::string* err)
{
    ByteReader r{ payload.data(), payload.size(), 0u };
    SortieTelemetryTick t = prev;
    t.tick_index = tick_index;
    t.events.clear();

    uint16_t mask = 0u;
    if (!r.u64(t.flip_gen) || !r.u64(t.mono_us) || !r.f32(t.dt_sec) || !r.u16(mask)) {
        if (err) *err = "Truncated OVRP delta header";
        return false;
    }
    if (t.dt_sec <= 0.0f || t.dt_sec > 5.0f) {
        if (err) *err = "Out-of-range dt_sec in OVRP delta";
        return false;
    }
    if ((mask & kDeltaScene) && !r.u32(t.scene_vtable)) return false;
    if ((mask & kDeltaPadButtons) && !r.u16(t.pad_buttons)) return false;
    if (mask & kDeltaSticks) {
        if (!r.i8(t.stick_lx) || !r.i8(t.stick_ly) ||
            !r.i8(t.stick_rx) || !r.i8(t.stick_ry)) {
            return false;
        }
    }
    if (mask & kDeltaCamPresent) {
        uint8_t hc = 0u;
        if (!r.u8(hc) || hc > 1u) return false;
        t.has_camera = (hc != 0u);
        if (!t.has_camera) {
            t.cam_pos[0] = t.cam_pos[1] = t.cam_pos[2] = 0.0f;
            t.cam_fov_deg = 60.0f;
            t.cam_aspect = 16.0f / 9.0f;
        }
    }
    if (mask & kDeltaCamPos) {
        if (!r.f32(t.cam_pos[0]) || !r.f32(t.cam_pos[1]) || !r.f32(t.cam_pos[2])) return false;
    }
    if (mask & kDeltaCamLens) {
        if (!r.f32(t.cam_fov_deg) || !r.f32(t.cam_aspect)) return false;
    }

    for (auto& e : t.entities) {
        uint8_t em = 0u;
        if (!r.u8(em)) {
            if (err) *err = "Truncated entity delta mask";
            return false;
        }
        if (em & kEntDeltaMeta) {
            uint8_t k = 0u;
            if (!r.u8(k) || k > 3u || !r.u8(e.team_id) || !r.u16(e.state_flags)) return false;
            e.kind = static_cast<SortieEntityKind>(k);
        }
        if (em & kEntDeltaPos) {
            if (!r.f32(e.pos[0]) || !r.f32(e.pos[1]) || !r.f32(e.pos[2])) return false;
        }
        if (em & kEntDeltaVel) {
            if (!r.f32(e.vel[0]) || !r.f32(e.vel[1]) || !r.f32(e.vel[2])) return false;
        }
        if (em & kEntDeltaAngles) {
            if (!r.f32(e.yaw_rad) || !r.f32(e.pitch_rad)) return false;
        }
        if (em & kEntDeltaVitals) {
            uint32_t ap_u32 = 0u;
            if (!r.u32(ap_u32) || !r.f32(e.en)) return false;
            e.ap = static_cast<int32_t>(ap_u32);
        }
    }

    if (mask & kDeltaEvents) {
        if (!read_events(r, t.events)) {
            if (err) *err = "Malformed events in OVRP delta";
            return false;
        }
    }
    if (r.pos != r.len) {
        if (err) *err = "Trailing bytes in OVRP delta chunk";
        return false;
    }
    *out = std::move(t);
    return true;
}

struct ChunkView {
    uint8_t                  type       = 0u;
    uint8_t                  flags      = 0u;
    uint32_t                 tick_index = 0u;
    std::span<const uint8_t> payload{};
};

bool read_next_chunk(std::span<const uint8_t> bytes,
                     size_t& cursor,
                     ChunkView* out,
                     std::string* err)
{
    if (bytes.size() - cursor < kChunkHeaderBytes + kChunkCrcBytes) {
        if (err) *err = "Truncated OVRP chunk envelope";
        return false;
    }
    ByteReader hdr{ bytes.data() + cursor, kChunkHeaderBytes, 0u };
    uint8_t type = 0u, flags = 0u;
    uint16_t rsv = 0u;
    uint32_t tick = 0u, plen = 0u;
    hdr.u8(type);
    hdr.u8(flags);
    hdr.u16(rsv);
    hdr.u32(tick);
    hdr.u32(plen);

    if (plen > kMaxChunkPayload || bytes.size() - cursor < kChunkHeaderBytes + plen + kChunkCrcBytes) {
        if (err) *err = "Truncated or oversized OVRP chunk payload";
        return false;
    }
    const uint32_t actual_crc = crc32_ieee(
        std::span<const uint8_t>(bytes.data() + cursor, kChunkHeaderBytes + plen));
    ByteReader crc_r{ bytes.data() + cursor + kChunkHeaderBytes + plen, kChunkCrcBytes, 0u };
    uint32_t expect_crc = 0u;
    crc_r.u32(expect_crc);
    if (actual_crc != expect_crc) {
        if (err) *err = "OVRP chunk CRC32 mismatch";
        return false;
    }
    out->type       = type;
    out->flags      = flags;
    out->tick_index = tick;
    out->payload    = std::span<const uint8_t>(bytes.data() + cursor + kChunkHeaderBytes, plen);
    cursor += kChunkHeaderBytes + plen + kChunkCrcBytes;
    return true;
}

std::string json_escape(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + 4u);
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(static_cast<char>(c));
        } else if (c >= 0x20u && c != 0x7Fu) {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

/* Equivalent 30->N Hz vertical drag helper matching acv_fps.cpp's Euler integration model. */
float sim_equivalent_drag_60(float c, float dt)
{
    constexpr float kDt30Thresh = (1.0f / 30.0f) - 1e-4f;
    const float cc = std::clamp(c, 0.0f, 1.0f);
    if (dt >= kDt30Thresh) return cc;
    const float r30 = 1.0f - 2.0f * cc;
    if (r30 <= 0.0f) return 0.0f;
    const float r_step = std::pow(r30, dt * 30.0f);
    return std::clamp((1.0f - r_step) / (dt * 60.0f), 0.0f, 1.0f);
}

struct SimAcState {
    float   pos[3]            = { 0.0f, 24.0f, 0.0f };
    float   vel[3]            = { 0.0f, 0.0f, 0.0f };
    int32_t blade_cooldown_30 = 0;
    float   cooldown_accum    = 0.0f;
    bool    grounded          = false;
};

/* Simulate N seconds of an AC boost-glide + dive + Havok terrain raycast landing + melee cooldown. */
SimAcState run_ac_sim_stream(uint32_t base_ticks_60,
                             int substeps_per_60,
                             bool apply_os_jitter,
                             int async_raycast_slip_ticks)
{
    SimAcState st{};
    const uint32_t total_steps = base_ticks_60 * static_cast<uint32_t>(substeps_per_60);
    const float base_dt = 1.0f / (60.0f * static_cast<float>(substeps_per_60));
    int pending_ground_raycast_delay = -1;

    for (uint32_t step = 0u; step < total_steps; ++step) {
        const float t_nom = static_cast<float>(step) * base_dt;
        float dt = base_dt;
        if (apply_os_jitter) {
            /* Realistic +-0.25 ms host VBlank jitter plus a single 1-frame compositor/PSO hitch. */
            const float jitter_s = 0.00025f * std::sin(static_cast<float>(step) * 1.73205f) +
                                   ((step == 210u) ? base_dt : 0.0f);
            dt = std::max(0.001f, base_dt + jitter_s);
        }

        /* Deterministic scripted input stream depending only on nominal command window: */
        const bool hi_boost = (t_nom >= 0.5f && t_nom < 3.5f);
        const bool dive     = (t_nom >= 2.0f && t_nom < 5.0f);
        const bool melee    = (step == total_steps / 4u);

        if (melee && st.blade_cooldown_30 == 0) {
            st.blade_cooldown_30 = 45; /* 1.5s at 30 Hz */
            st.cooldown_accum = 0.0f;
        }
        if (st.blade_cooldown_30 > 0) {
            st.cooldown_accum += dt * 30.0f;
            while (st.cooldown_accum >= 1.0f - 1e-6f && st.blade_cooldown_30 > 0) {
                st.cooldown_accum -= 1.0f;
                --st.blade_cooldown_30;
            }
        }

        const float ax = hi_boost ? 48.0f : 12.0f;
        const float az = hi_boost ? 26.0f : -6.0f;
        const float ay = st.grounded ? 0.0f : (dive ? -180.0f : -45.0f);

        st.vel[0] += ax * dt;
        st.vel[2] += az * dt;
        st.vel[1] += ay * dt;

        /* Horizontal & vertical drag matching guest VerticalIntegrate + Euler compensation. */
        const float h_decay = std::pow(0.86f, dt * 30.0f);
        st.vel[0] *= h_decay;
        st.vel[2] *= h_decay;
        if (!st.grounded && st.vel[1] < 0.0f && ay < 0.0f) {
            const float c_eff = sim_equivalent_drag_60(0.38f, dt);
            const float drag = c_eff * std::fabs(st.vel[1]) * dt * 60.0f;
            if (drag < std::fabs(st.vel[1])) {
                st.vel[1] += drag; /* upward drag opposing negative vy */
            }
        }

        st.pos[0] += st.vel[0] * dt;
        st.pos[1] += st.vel[1] * dt;
        st.pos[2] += st.vel[2] * dt;

        /* Asynchronous WorldRayCastPair terrain contact check (tid=12 RAYCAST):
         * If worker thread finishes on tick N+1 instead of N, landing clamp & ground friction
         * engage one tick later. */
        if (!st.grounded && st.pos[1] <= 18.0f) {
            if (pending_ground_raycast_delay < 0) {
                pending_ground_raycast_delay = async_raycast_slip_ticks;
            }
            if (pending_ground_raycast_delay == 0) {
                st.pos[1] = 18.0f;
                if (hi_boost) {
                    /* Wall-kick / boost-glide contact impulse triggered when WorldRayCastPair resolves */
                    st.vel[0] += 24.0f;
                    st.vel[1]  = 16.0f;
                    st.vel[2] -= 14.0f;
                    pending_ground_raycast_delay = -1;
                } else {
                    st.grounded = true;
                    st.vel[1]   = 0.0f;
                    st.vel[0]  *= 0.72f;
                    st.vel[2]  *= 0.72f;
                }
            } else {
                --pending_ground_raycast_delay;
            }
        }
    }
    return st;
}

float dist3(const float a[3], const float b[3])
{
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

/* Global optional live runtime recorder state */
struct LiveTelemetryGlobal {
    std::mutex              mtx;
    std::atomic<bool>       active{ false };
    SortieTelemetryRecorder recorder;
    uint32_t                next_tick    = 0u;
    uint32_t                prev_scene   = 0u;
    uint32_t                prev_kicks   = 0u;
    float                   prev_vclose  = 0.0f;
};

LiveTelemetryGlobal g_live_tel{};

} // namespace

bool SortieEntityTransform::operator==(const SortieEntityTransform& o) const
{
    return entity_id == o.entity_id &&
           kind == o.kind &&
           team_id == o.team_id &&
           state_flags == o.state_flags &&
           f32_bits(pos[0]) == f32_bits(o.pos[0]) &&
           f32_bits(pos[1]) == f32_bits(o.pos[1]) &&
           f32_bits(pos[2]) == f32_bits(o.pos[2]) &&
           f32_bits(vel[0]) == f32_bits(o.vel[0]) &&
           f32_bits(vel[1]) == f32_bits(o.vel[1]) &&
           f32_bits(vel[2]) == f32_bits(o.vel[2]) &&
           f32_bits(yaw_rad) == f32_bits(o.yaw_rad) &&
           f32_bits(pitch_rad) == f32_bits(o.pitch_rad) &&
           ap == o.ap &&
           f32_bits(en) == f32_bits(o.en);
}

bool SortieCombatEvent::operator==(const SortieCombatEvent& o) const
{
    return kind == o.kind &&
           actor_id == o.actor_id &&
           target_id == o.target_id &&
           param_u32 == o.param_u32 &&
           f32_bits(value_f32) == f32_bits(o.value_f32);
}

bool SortieTelemetryTick::operator==(const SortieTelemetryTick& o) const
{
    if (tick_index != o.tick_index ||
        flip_gen != o.flip_gen ||
        mono_us != o.mono_us ||
        f32_bits(dt_sec) != f32_bits(o.dt_sec) ||
        scene_vtable != o.scene_vtable ||
        pad_buttons != o.pad_buttons ||
        stick_lx != o.stick_lx ||
        stick_ly != o.stick_ly ||
        stick_rx != o.stick_rx ||
        stick_ry != o.stick_ry ||
        has_camera != o.has_camera) {
        return false;
    }
    if (has_camera) {
        if (f32_bits(cam_pos[0]) != f32_bits(o.cam_pos[0]) ||
            f32_bits(cam_pos[1]) != f32_bits(o.cam_pos[1]) ||
            f32_bits(cam_pos[2]) != f32_bits(o.cam_pos[2]) ||
            f32_bits(cam_fov_deg) != f32_bits(o.cam_fov_deg) ||
            f32_bits(cam_aspect) != f32_bits(o.cam_aspect)) {
            return false;
        }
    }
    return entities == o.entities && events == o.events;
}

bool encode_sortie_telemetry_stream(const SortieSessionMeta& meta,
                                    std::span<const SortieTelemetryTick> ticks,
                                    std::vector<uint8_t>* out_bytes,
                                    std::string* err)
{
    if (!out_bytes) {
        if (err) *err = "Missing out_bytes";
        return false;
    }
    std::vector<uint8_t> session_payload;
    if (!serialize_session_payload(meta, session_payload, err)) {
        return false;
    }

    std::vector<uint8_t> stream;
    stream.reserve(64u + ticks.size() * 96u);
    /* 8-byte file preamble: "OVRP", version=1, reserved=0,0,0 */
    stream.insert(stream.end(), kMagic, kMagic + 4);
    stream.push_back(kSortieTelemetryVersion);
    stream.push_back(0u);
    stream.push_back(0u);
    stream.push_back(0u);
    append_chunk(stream, kChunkSessionHdr, 0u, 0u, session_payload);

    std::vector<uint8_t> payload;
    payload.reserve(1024u);
    for (size_t i = 0; i < ticks.size(); ++i) {
        const auto& t = ticks[i];
        if (t.tick_index != static_cast<uint32_t>(i)) {
            if (err) *err = "Telemetry tick_index must be contiguous starting at 0";
            return false;
        }
        if (!validate_tick(t, err)) {
            return false;
        }
        const bool want_keyframe = (i == 0u) ||
                                   ((t.tick_index % meta.keyframe_interval) == 0u) ||
                                   !can_encode_as_delta(ticks[i - 1u], t);
        if (want_keyframe) {
            serialize_keyframe_payload(t, payload);
            append_chunk(stream, kChunkKeyframe, 0u, t.tick_index, payload);
        } else {
            serialize_delta_payload(ticks[i - 1u], t, payload);
            append_chunk(stream, kChunkDelta, 0u, t.tick_index, payload);
        }
    }

    *out_bytes = std::move(stream);
    return true;
}

bool decode_sortie_telemetry_stream(std::span<const uint8_t> bytes,
                                    SortieSessionMeta* out_meta,
                                    std::vector<SortieTelemetryTick>* out_ticks,
                                    std::vector<uint32_t>* out_keyframe_ticks,
                                    std::string* err)
{
    if (!out_meta || !out_ticks) {
        if (err) *err = "Missing output pointers";
        return false;
    }
    if (bytes.size() < 8u + kChunkHeaderBytes + kChunkCrcBytes) {
        if (err) *err = "Truncated OVRP file header";
        return false;
    }
    if (std::memcmp(bytes.data(), kMagic, 4) != 0 || bytes[4] != kSortieTelemetryVersion ||
        bytes[5] != 0u || bytes[6] != 0u || bytes[7] != 0u) {
        if (err) *err = "Invalid OVRP magic or unsupported version";
        return false;
    }

    size_t cursor = 8u;
    ChunkView ch{};
    if (!read_next_chunk(bytes, cursor, &ch, err) || ch.type != kChunkSessionHdr) {
        if (err && err->empty()) *err = "Missing OVRP session header chunk";
        return false;
    }
    SortieSessionMeta meta{};
    if (!parse_session_payload(ch.payload, &meta, err)) {
        return false;
    }

    std::vector<SortieTelemetryTick> ticks;
    std::vector<uint32_t> keyframes;
    while (cursor < bytes.size()) {
        if (!read_next_chunk(bytes, cursor, &ch, err)) {
            return false;
        }
        const uint32_t expected_idx = static_cast<uint32_t>(ticks.size());
        if (ch.tick_index != expected_idx) {
            if (err) *err = "Non-contiguous tick_index in OVRP stream";
            return false;
        }
        SortieTelemetryTick t{};
        if (ch.type == kChunkKeyframe) {
            if (!parse_keyframe_payload(ch.tick_index, ch.payload, &t, err)) return false;
            keyframes.push_back(ch.tick_index);
        } else if (ch.type == kChunkDelta) {
            if (ticks.empty()) {
                if (err) *err = "OVRP delta chunk encountered before initial keyframe";
                return false;
            }
            if (!apply_delta_payload(ch.tick_index, ticks.back(), ch.payload, &t, err)) {
                if (err && err->empty()) *err = "Failed to decode OVRP delta chunk";
                return false;
            }
        } else {
            if (err) *err = "Unknown OVRP chunk type";
            return false;
        }
        ticks.push_back(std::move(t));
    }

    *out_meta  = std::move(meta);
    *out_ticks = std::move(ticks);
    if (out_keyframe_ticks) *out_keyframe_ticks = std::move(keyframes);
    return true;
}

bool seek_sortie_telemetry_tick(std::span<const uint8_t> bytes,
                                uint32_t target_tick_index,
                                SortieTelemetryTick* out_tick,
                                std::string* err)
{
    if (!out_tick) {
        if (err) *err = "Missing out_tick";
        return false;
    }
    if (bytes.size() < 8u + kChunkHeaderBytes + kChunkCrcBytes ||
        std::memcmp(bytes.data(), kMagic, 4) != 0 || bytes[4] != kSortieTelemetryVersion) {
        if (err) *err = "Invalid OVRP stream header";
        return false;
    }

    size_t cursor = 8u;
    ChunkView ch{};
    if (!read_next_chunk(bytes, cursor, &ch, err) || ch.type != kChunkSessionHdr) {
        if (err && err->empty()) *err = "Missing OVRP session header";
        return false;
    }
    SortieSessionMeta meta{};
    if (!parse_session_payload(ch.payload, &meta, err)) return false;

    /* Scan chunk headers (verifying CRCs without decoding skipped keyframe intervals)
     * to locate the latest keyframe <= target_tick_index. */
    size_t best_kf_offset = 0u;
    bool   found_kf       = false;
    bool   saw_target     = false;
    while (cursor < bytes.size()) {
        const size_t chunk_start = cursor;
        if (!read_next_chunk(bytes, cursor, &ch, err)) return false;
        if (ch.type == kChunkKeyframe && ch.tick_index <= target_tick_index) {
            best_kf_offset = chunk_start;
            found_kf       = true;
        }
        if (ch.tick_index == target_tick_index) {
            saw_target = true;
            break;
        }
        if (ch.tick_index > target_tick_index) break;
    }
    if (!found_kf || !saw_target) {
        if (err) *err = "Target tick_index not present in OVRP stream";
        return false;
    }

    /* Decode from best_kf_offset through target_tick_index (at most keyframe_interval chunks). */
    size_t decode_cursor = best_kf_offset;
    SortieTelemetryTick cur{};
    bool have_cur = false;
    while (decode_cursor < bytes.size()) {
        if (!read_next_chunk(bytes, decode_cursor, &ch, err)) return false;
        if (ch.type == kChunkKeyframe) {
            if (!parse_keyframe_payload(ch.tick_index, ch.payload, &cur, err)) return false;
            have_cur = true;
        } else if (ch.type == kChunkDelta) {
            if (!have_cur) return false;
            SortieTelemetryTick next{};
            if (!apply_delta_payload(ch.tick_index, cur, ch.payload, &next, err)) return false;
            cur = std::move(next);
        } else {
            return false;
        }
        if (ch.tick_index == target_tick_index) {
            *out_tick = std::move(cur);
            return true;
        }
    }
    return false;
}

std::string export_sortie_telemetry_jsonl(const SortieSessionMeta& meta,
                                          std::span<const SortieTelemetryTick> ticks)
{
    std::string out;
    out.reserve(256u + ticks.size() * 220u);
    char hdr[512];
    std::snprintf(
        hdr, sizeof(hdr),
        "{\"type\":\"session\",\"format\":\"OVRP\",\"version\":%u,\"title\":\"%s\","
        "\"sku\":\"%s\",\"sku_ver\":\"%s\",\"mode\":%u,\"vblank_mhz\":%u,"
        "\"keyframe_interval\":%u,\"start_unix\":%llu,\"pilot\":\"%s\",\"scene\":\"%s\",\"ticks\":%zu}\n",
        static_cast<unsigned>(kSortieTelemetryVersion),
        meta.title == SortieTitleId::Acvd ? "acvd" : "acv",
        json_escape(meta.sku_serial).c_str(),
        json_escape(meta.sku_version).c_str(),
        static_cast<unsigned>(meta.mode),
        meta.target_vblank_mhz,
        meta.keyframe_interval,
        static_cast<unsigned long long>(meta.start_unix_sec),
        json_escape(meta.pilot_tag).c_str(),
        json_escape(meta.scene_tag).c_str(),
        ticks.size());
    out += hdr;

    char buf[512];
    for (const auto& t : ticks) {
        std::snprintf(
            buf, sizeof(buf),
            "{\"type\":\"tick\",\"tick\":%u,\"flip\":%llu,\"us\":%llu,\"dt\":%.6f,"
            "\"scene_vt\":\"0x%08X\",\"pad\":\"0x%04X\",\"sticks\":[%d,%d,%d,%d],",
            t.tick_index,
            static_cast<unsigned long long>(t.flip_gen),
            static_cast<unsigned long long>(t.mono_us),
            clean_json_f32(t.dt_sec),
            t.scene_vtable,
            static_cast<unsigned>(t.pad_buttons),
            static_cast<int>(t.stick_lx), static_cast<int>(t.stick_ly),
            static_cast<int>(t.stick_rx), static_cast<int>(t.stick_ry));
        out += buf;
        if (t.has_camera) {
            std::snprintf(
                buf, sizeof(buf),
                "\"cam\":{\"pos\":[%.3f,%.3f,%.3f],\"fov\":%.2f,\"ar\":%.4f},",
                clean_json_f32(t.cam_pos[0]), clean_json_f32(t.cam_pos[1]), clean_json_f32(t.cam_pos[2]),
                clean_json_f32(t.cam_fov_deg), clean_json_f32(t.cam_aspect));
            out += buf;
        } else {
            out += "\"cam\":null,";
        }
        out += "\"entities\":[";
        for (size_t i = 0; i < t.entities.size(); ++i) {
            const auto& e = t.entities[i];
            std::snprintf(
                buf, sizeof(buf),
                "%s{\"id\":%u,\"kind\":%u,\"team\":%u,\"flags\":%u,"
                "\"pos\":[%.3f,%.3f,%.3f],\"vel\":[%.3f,%.3f,%.3f],"
                "\"yaw\":%.4f,\"pitch\":%.4f,\"ap\":%d,\"en\":%.1f}",
                i == 0u ? "" : ",",
                e.entity_id, static_cast<unsigned>(e.kind), static_cast<unsigned>(e.team_id),
                static_cast<unsigned>(e.state_flags),
                clean_json_f32(e.pos[0]), clean_json_f32(e.pos[1]), clean_json_f32(e.pos[2]),
                clean_json_f32(e.vel[0]), clean_json_f32(e.vel[1]), clean_json_f32(e.vel[2]),
                clean_json_f32(e.yaw_rad), clean_json_f32(e.pitch_rad),
                e.ap, clean_json_f32(e.en));
            out += buf;
        }
        out += "],\"events\":[";
        for (size_t i = 0; i < t.events.size(); ++i) {
            const auto& ev = t.events[i];
            std::snprintf(
                buf, sizeof(buf),
                "%s{\"kind\":%u,\"actor\":%u,\"target\":%u,\"param\":%u,\"val\":%.3f}",
                i == 0u ? "" : ",",
                static_cast<unsigned>(ev.kind), ev.actor_id, ev.target_id,
                ev.param_u32, clean_json_f32(ev.value_f32));
            out += buf;
        }
        out += "]}\n";
    }
    return out;
}

SortieTelemetryRecorder::~SortieTelemetryRecorder()
{
    close();
}

bool SortieTelemetryRecorder::open(const std::filesystem::path& path,
                                   const SortieSessionMeta& meta,
                                   uint64_t max_file_bytes,
                                   std::string* err)
{
    close();
    std::vector<uint8_t> session_payload;
    if (!serialize_session_payload(meta, session_payload, err)) return false;

    std::vector<uint8_t> hdr;
    hdr.insert(hdr.end(), kMagic, kMagic + 4);
    hdr.push_back(kSortieTelemetryVersion);
    hdr.push_back(0u);
    hdr.push_back(0u);
    hdr.push_back(0u);
    append_chunk(hdr, kChunkSessionHdr, 0u, 0u, session_payload);
    if (hdr.size() > max_file_bytes) {
        if (err) *err = "max_file_bytes too small for OVRP session header";
        return false;
    }

    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
#ifdef _WIN32
    fp_ = _wfopen(path.c_str(), L"wb");
#else
    fp_ = std::fopen(path.c_str(), "wb");
#endif
    if (!fp_) {
        if (err) *err = "Failed to open sortie telemetry output file";
        return false;
    }
    if (std::fwrite(hdr.data(), 1u, hdr.size(), fp_) != hdr.size()) {
        std::fclose(fp_);
        fp_ = nullptr;
        if (err) *err = "Failed writing OVRP session header";
        return false;
    }
    std::fflush(fp_);
    meta_           = meta;
    has_prev_       = false;
    size_capped_    = false;
    ticks_written_  = 0u;
    bytes_written_  = hdr.size();
    max_file_bytes_ = max_file_bytes;
    return true;
}

bool SortieTelemetryRecorder::append_tick(const SortieTelemetryTick& input_tick, std::string* err)
{
    if (!fp_) {
        if (err) *err = "SortieTelemetryRecorder is not open";
        return false;
    }
    if (size_capped_) return true;

    SortieTelemetryTick t = input_tick;
    t.tick_index = ticks_written_;
    if (!validate_tick(t, err)) return false;

    const bool want_kf = !has_prev_ ||
                         ((t.tick_index % meta_.keyframe_interval) == 0u) ||
                         !can_encode_as_delta(prev_tick_, t);
    std::vector<uint8_t> payload;
    if (want_kf) {
        serialize_keyframe_payload(t, payload);
    } else {
        serialize_delta_payload(prev_tick_, t, payload);
    }
    std::vector<uint8_t> chunk;
    chunk.reserve(kChunkHeaderBytes + payload.size() + kChunkCrcBytes);
    append_chunk(chunk, want_kf ? kChunkKeyframe : kChunkDelta, 0u, t.tick_index, payload);

    if (bytes_written_ + chunk.size() > max_file_bytes_) {
        size_capped_ = true;
        std::fflush(fp_);
        return true;
    }
    if (std::fwrite(chunk.data(), 1u, chunk.size(), fp_) != chunk.size()) {
        if (err) *err = "Short write appending OVRP chunk";
        return false;
    }
    if ((ticks_written_ & 63u) == 63u) {
        std::fflush(fp_);
    }
    prev_tick_ = std::move(t);
    has_prev_  = true;
    ++ticks_written_;
    bytes_written_ += chunk.size();
    return true;
}

void SortieTelemetryRecorder::close()
{
    if (fp_) {
        std::fflush(fp_);
        std::fclose(fp_);
        fp_ = nullptr;
    }
}

DeterminismAuditReport run_simulation_determinism_audit(uint32_t num_ticks)
{
    DeterminismAuditReport rep{};
    rep.simulated_ticks = num_ticks;

    /* 1. Identical fixed 60 Hz dt + synchronous callbacks -> bit-identical baseline (0.0f drift). */
    const SimAcState ref_60_a = run_ac_sim_stream(num_ticks, 1, false, 0);
    const SimAcState ref_60_b = run_ac_sim_stream(num_ticks, 1, false, 0);
    rep.ideal_fixed_dt_drift_m = dist3(ref_60_a.pos, ref_60_b.pos);

    /* 2. Realistic +-0.25 ms OS frame-time jitter through live dt estimator & Euler drag. */
    const SimAcState jitter_60 = run_ac_sim_stream(num_ticks, 1, true, 0);
    rep.wallclock_dt_jitter_drift_m   = dist3(ref_60_a.pos, jitter_60.pos);
    rep.wallclock_countdown_tick_skew = std::abs(ref_60_a.blade_cooldown_30 - jitter_60.blade_cooldown_30);

    /* 3. Cross-framerate tier drift: 60 Hz vs 90 Hz (Online Max) and 120 Hz (Offline). */
    const SimAcState sim_120 = run_ac_sim_stream(num_ticks, 2, false, 0);
    /* 90 Hz = 1.5x ticks of 60 Hz over the same nominal duration */
    SimAcState sim_90{};
    {
        const uint32_t ticks_90 = (num_ticks * 3u) / 2u;
        const float dt_90 = 1.0f / 90.0f;
        for (uint32_t step = 0u; step < ticks_90; ++step) {
            const float t_nom = static_cast<float>(step) * dt_90;
            const bool hi_boost = (t_nom >= 0.5f && t_nom < 3.5f);
            const bool dive     = (t_nom >= 2.0f && t_nom < 5.0f);
            const float ax = hi_boost ? 48.0f : 12.0f;
            const float az = hi_boost ? 26.0f : -6.0f;
            const float ay = sim_90.grounded ? 0.0f : (dive ? -180.0f : -45.0f);
            sim_90.vel[0] = (sim_90.vel[0] + ax * dt_90) * std::pow(0.86f, dt_90 * 30.0f);
            sim_90.vel[2] = (sim_90.vel[2] + az * dt_90) * std::pow(0.86f, dt_90 * 30.0f);
            sim_90.vel[1] += ay * dt_90;
            if (!sim_90.grounded && sim_90.vel[1] < 0.0f && ay < 0.0f) {
                const float c_eff = sim_equivalent_drag_60(0.38f, dt_90);
                const float drag = c_eff * std::fabs(sim_90.vel[1]) * dt_90 * 60.0f;
                if (drag < std::fabs(sim_90.vel[1])) sim_90.vel[1] += drag;
            }
            sim_90.pos[0] += sim_90.vel[0] * dt_90;
            sim_90.pos[1] += sim_90.vel[1] * dt_90;
            sim_90.pos[2] += sim_90.vel[2] * dt_90;
            if (!sim_90.grounded && sim_90.pos[1] <= 18.0f) {
                sim_90.pos[1] = 18.0f;
                if (hi_boost) {
                    sim_90.vel[0] += 24.0f;
                    sim_90.vel[1]  = 16.0f;
                    sim_90.vel[2] -= 14.0f;
                } else {
                    sim_90.grounded = true;
                    sim_90.vel[1]   = 0.0f;
                    sim_90.vel[0]  *= 0.72f;
                    sim_90.vel[2]  *= 0.72f;
                }
            }
        }
    }
    rep.tier_60_vs_90hz_drift_m  = dist3(ref_60_a.pos, sim_90.pos);
    rep.tier_60_vs_120hz_drift_m = dist3(ref_60_a.pos, sim_120.pos);

    /* 4. Asynchronous Havok raycast worker completion slip (tid=12 RAYCAST N vs N+1) under locked dt. */
    const SimAcState async_slip = run_ac_sim_stream(num_ticks, 1, false, 1);
    rep.async_raycast_1tick_slip_drift_m = dist3(ref_60_a.pos, async_slip.pos);

    /* 5. P2P remote peer authority gap: remote peer maneuvers are received as 30 Hz NetVsScene
     * entity transform packets, never as remote pad inputs. Input-only local capture leaves
     * remote AC at spawn (0, 120, 200) while actual P2P peer moved across arena. */
    const float remote_spawn[3]  = { 0.0f, 24.0f, 200.0f };
    const float remote_actual[3] = { ref_60_a.pos[0] - 85.0f, ref_60_a.pos[1], 200.0f - ref_60_a.pos[2] };
    rep.p2p_input_only_remote_pos_error_m = dist3(remote_spawn, remote_actual);

    /* 6. OVRP v1 entity-transform snapshot round-trip error. */
    SortieSessionMeta meta{};
    meta.title = SortieTitleId::Acvd;
    meta.mode  = SortieSessionMode::FreeBattleP2P;
    meta.sku_serial = "BLUS31194";
    meta.sku_version = "01.02";

    SortieTelemetryTick sample{};
    sample.tick_index = 0u;
    sample.flip_gen   = 1ull;
    sample.mono_us    = 16667ull;
    sample.dt_sec     = 1.0f / 60.0f;
    SortieEntityTransform local_ent{};
    local_ent.entity_id = 1u;
    local_ent.kind      = SortieEntityKind::LocalAc;
    local_ent.pos[0]    = ref_60_a.pos[0];
    local_ent.pos[1]    = ref_60_a.pos[1];
    local_ent.pos[2]    = ref_60_a.pos[2];
    SortieEntityTransform remote_ent{};
    remote_ent.entity_id = 2u;
    remote_ent.kind      = SortieEntityKind::RemotePeerAc;
    remote_ent.pos[0]    = remote_actual[0];
    remote_ent.pos[1]    = remote_actual[1];
    remote_ent.pos[2]    = remote_actual[2];
    sample.entities.push_back(local_ent);
    sample.entities.push_back(remote_ent);

    std::vector<uint8_t> encoded;
    SortieSessionMeta dec_meta{};
    std::vector<SortieTelemetryTick> dec_ticks;
    if (encode_sortie_telemetry_stream(meta, std::span<const SortieTelemetryTick>(&sample, 1u), &encoded) &&
        decode_sortie_telemetry_stream(encoded, &dec_meta, &dec_ticks) &&
        dec_ticks.size() == 1u && dec_ticks[0].entities.size() == 2u) {
        rep.snapshot_telemetry_max_error_m = std::max(
            dist3(ref_60_a.pos, dec_ticks[0].entities[0].pos),
            dist3(remote_actual, dec_ticks[0].entities[1].pos));
    } else {
        rep.snapshot_telemetry_max_error_m = 9999.0f;
    }

    rep.requires_entity_transform_snapshots =
        (rep.wallclock_dt_jitter_drift_m > 0.01f) ||
        (rep.async_raycast_1tick_slip_drift_m > 0.01f) ||
        (rep.p2p_input_only_remote_pos_error_m > 1.0f);
    return rep;
}

void sortie_telemetry_init_from_env(SortieTitleId title, bool online_locked, uint32_t target_vblank_mhz)
{
    const char* raw_path = std::getenv("ACV_SORTIE_TELEMETRY_PATH");
    if (!raw_path || !raw_path[0]) return;

    std::lock_guard<std::mutex> lk(g_live_tel.mtx);
    if (g_live_tel.recorder.is_open()) return;

    SortieSessionMeta meta{};
    meta.title             = title;
    meta.mode              = online_locked ? SortieSessionMode::FreeBattleP2P : SortieSessionMode::Offline;
    meta.target_vblank_mhz = target_vblank_mhz ? target_vblank_mhz : 60000u;
    meta.keyframe_interval = kDefaultKeyframeInterval;
    meta.start_unix_sec    = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
    const overed::SkuDescriptor& sku = overed::active_sku_for_title(
        (title == SortieTitleId::Acvd) ? overed::TitleId::Acvd : overed::TitleId::Acv);
    meta.sku_serial  = sku.serial;
    meta.sku_version = sku.required_update_version;

    std::string err;
    if (g_live_tel.recorder.open(std::filesystem::path(raw_path), meta, kDefaultMaxTelemetryFileBytes, &err)) {
        g_live_tel.next_tick   = 0u;
        g_live_tel.prev_scene  = 0u;
        g_live_tel.prev_kicks  = 0u;
        g_live_tel.prev_vclose = 0.0f;
        g_live_tel.active.store(true, std::memory_order_release);
        std::printf("[overedv-telemetry] OVRP v1 sortie telemetry armed -> %s\n", raw_path);
        std::fflush(stdout);
    } else {
        std::fprintf(stderr, "[overedv-telemetry] failed to open '%s': %s\n", raw_path, err.c_str());
    }
}

bool sortie_telemetry_env_active()
{
    return g_live_tel.active.load(std::memory_order_acquire);
}

void sortie_telemetry_record_live_flip(uint64_t flip_gen,
                                       uint64_t mono_us,
                                       float dt_sec,
                                       uint32_t scene_vtable,
                                       bool has_local_ac,
                                       uint32_t local_ac_id,
                                       const float local_pos[3],
                                       const float local_vel[3],
                                       bool has_camera,
                                       const float cam_pos[3],
                                       float cam_fov_deg,
                                       float cam_aspect,
                                       float last_col_vclose_kmh,
                                       uint32_t kick_count)
{
    if (!g_live_tel.active.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(g_live_tel.mtx);
    if (!g_live_tel.recorder.is_open()) return;

    SortieTelemetryTick t{};
    t.tick_index   = g_live_tel.next_tick;
    t.flip_gen     = flip_gen;
    t.mono_us      = mono_us;
    t.dt_sec       = (std::isfinite(dt_sec) && dt_sec > 0.0f && dt_sec <= 2.0f) ? dt_sec : (1.0f / 60.0f);
    t.scene_vtable = scene_vtable;
    if (has_camera && cam_pos &&
        std::isfinite(cam_pos[0]) && std::isfinite(cam_pos[1]) && std::isfinite(cam_pos[2]) &&
        std::isfinite(cam_fov_deg) && std::isfinite(cam_aspect)) {
        t.has_camera  = true;
        t.cam_pos[0]  = cam_pos[0];
        t.cam_pos[1]  = cam_pos[1];
        t.cam_pos[2]  = cam_pos[2];
        t.cam_fov_deg = cam_fov_deg;
        t.cam_aspect  = cam_aspect;
    }
    if (has_local_ac && local_pos && local_vel &&
        std::isfinite(local_pos[0]) && std::isfinite(local_pos[1]) && std::isfinite(local_pos[2]) &&
        std::isfinite(local_vel[0]) && std::isfinite(local_vel[1]) && std::isfinite(local_vel[2])) {
        SortieEntityTransform ent{};
        ent.entity_id = local_ac_id;
        ent.kind      = SortieEntityKind::LocalAc;
        ent.pos[0]    = local_pos[0];
        ent.pos[1]    = local_pos[1];
        ent.pos[2]    = local_pos[2];
        ent.vel[0]    = local_vel[0];
        ent.vel[1]    = local_vel[1];
        ent.vel[2]    = local_vel[2];
        t.entities.push_back(ent);
    }
    if (scene_vtable != g_live_tel.prev_scene) {
        SortieCombatEvent ev{};
        ev.kind      = SortieEventKind::SceneTransition;
        ev.param_u32 = scene_vtable;
        t.events.push_back(ev);
        g_live_tel.prev_scene = scene_vtable;
    }
    if (kick_count > g_live_tel.prev_kicks) {
        SortieCombatEvent ev{};
        ev.kind      = SortieEventKind::KickBoost;
        ev.actor_id  = local_ac_id;
        ev.param_u32 = kick_count;
        t.events.push_back(ev);
        g_live_tel.prev_kicks = kick_count;
    }
    if (std::isfinite(last_col_vclose_kmh) &&
        std::fabs(last_col_vclose_kmh - g_live_tel.prev_vclose) > 1e-3f &&
        last_col_vclose_kmh > 0.01f) {
        SortieCombatEvent ev{};
        ev.kind      = SortieEventKind::BodyCollision;
        ev.actor_id  = local_ac_id;
        ev.value_f32 = last_col_vclose_kmh;
        t.events.push_back(ev);
        g_live_tel.prev_vclose = last_col_vclose_kmh;
    }
    if (g_live_tel.recorder.append_tick(t)) {
        ++g_live_tel.next_tick;
    }
}

void sortie_telemetry_shutdown()
{
    std::lock_guard<std::mutex> lk(g_live_tel.mtx);
    g_live_tel.active.store(false, std::memory_order_release);
    g_live_tel.recorder.close();
}

} // namespace acv
