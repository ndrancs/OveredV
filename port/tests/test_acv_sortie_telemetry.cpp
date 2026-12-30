/*
 * OveredV Simulation Determinism Audit & Sortie Telemetry / Replay Spike Tests (#59)
 */

#include "acv_sortie_telemetry.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static std::vector<acv::SortieTelemetryTick> build_synthetic_sortie(uint32_t num_ticks)
{
    std::vector<acv::SortieTelemetryTick> ticks;
    ticks.reserve(num_ticks);
    for (uint32_t i = 0; i < num_ticks; ++i) {
        const float t = static_cast<float>(i) / 60.0f;
        acv::SortieTelemetryTick tk{};
        tk.tick_index   = i;
        tk.flip_gen     = 1000ull + i;
        tk.mono_us      = static_cast<uint64_t>(i) * 16667ull;
        tk.dt_sec       = 1.0f / 60.0f;
        tk.scene_vtable = (i < 15u) ? 0x01C9CE50u : 0x01CA12C0u;
        tk.pad_buttons  = (i % 45u < 12u) ? 0x8200u : 0x0200u;
        tk.stick_lx     = static_cast<int8_t>(std::lround(64.0f * std::sin(t * 1.4f)));
        tk.stick_ly     = 110;
        tk.stick_rx     = static_cast<int8_t>(std::lround(40.0f * std::cos(t * 0.9f)));
        tk.stick_ry     = -12;

        tk.has_camera   = true;
        tk.cam_pos[0]   = 42.0f * t - 8.0f;
        tk.cam_pos[1]   = 26.0f + 4.0f * std::sin(t * 2.0f);
        tk.cam_pos[2]   = 15.0f * t - 14.0f;
        tk.cam_fov_deg  = (i >= 180u && i < 240u) ? 38.0f : 62.0f;
        tk.cam_aspect   = 16.0f / 9.0f;

        /* 4 AC/UNAC entities simulating an ACVD 2v2 (Pilot + UNAC vs Remote Peer + UNAC). */
        const size_t active_ents = (i < 420u) ? 4u : 3u; /* Entity 4 destroyed at tick 420 -> roster change triggers keyframe */
        for (size_t e = 0; e < active_ents; ++e) {
            acv::SortieEntityTransform ent{};
            ent.entity_id   = static_cast<uint32_t>(100u + e);
            ent.kind        = (e == 0u) ? acv::SortieEntityKind::LocalAc
                            : (e == 1u) ? acv::SortieEntityKind::Unac
                            : (e == 2u) ? acv::SortieEntityKind::RemotePeerAc
                                        : acv::SortieEntityKind::Unac;
            ent.team_id     = (e < 2u) ? 1u : 2u;
            ent.state_flags = (i % 60u < 20u) ? 0x0003u : 0x0001u;
            const float phase = static_cast<float>(e) * 1.15f;
            /* Keep entity 1 stationary for brief windows to exercise zero-delta bitmask omission. */
            if (e == 1u && (i >= 90u && i < 115u)) {
                const float tp = 89.0f / 60.0f;
                ent.pos[0] = 35.0f * tp + 20.0f;
                ent.pos[1] = 18.0f;
                ent.pos[2] = -25.0f;
                ent.ap     = 34500;
                ent.en     = 8200.0f;
            } else {
                ent.pos[0]    = (35.0f + 4.0f * static_cast<float>(e)) * t + 20.0f * std::cos(phase);
                ent.pos[1]    = 18.0f + 14.0f * std::fabs(std::sin(t * 0.8f + phase));
                ent.pos[2]    = 18.0f * std::sin(t * 0.7f + phase) - 25.0f * static_cast<float>(e);
                ent.vel[0]    = 35.0f + 4.0f * static_cast<float>(e);
                ent.vel[1]    = 11.2f * std::cos(t * 0.8f + phase);
                ent.vel[2]    = 12.6f * std::cos(t * 0.7f + phase);
                ent.yaw_rad   = std::fmod(t * 0.45f + phase, 6.2831853f);
                ent.pitch_rad = 0.12f * std::sin(t * 1.1f);
                ent.ap        = 38000 - static_cast<int32_t>(i * (12u + e * 7u));
                ent.en        = 9500.0f - 1800.0f * std::fabs(std::sin(t * 1.5f));
            }
            tk.entities.push_back(ent);
        }

        if (i == 120u) {
            tk.events.push_back({ acv::SortieEventKind::KickBoost, 100u, 102u, 1u, 0.0f });
            tk.events.push_back({ acv::SortieEventKind::BodyCollision, 100u, 102u, 0u, 412.65f });
        }
        if (i == 420u) {
            tk.events.push_back({ acv::SortieEventKind::EntityDestroyed, 100u, 103u, 7820u, 2850.0f });
        }
        ticks.push_back(std::move(tk));
    }
    return ticks;
}

static void test_determinism_audit_findings()
{
    const auto rep = acv::run_simulation_determinism_audit(600u);
    std::printf(
        "Determinism audit (%u ticks / 10.0s):\n"
        "  ideal fixed-dt drift           : %.6f m\n"
        "  +-0.25 ms OS dt jitter drift   : %.4f m (countdown skew=%d)\n"
        "  60 Hz vs 90 Hz Online drift    : %.4f m\n"
        "  60 Hz vs 120 Hz Offline drift  : %.4f m\n"
        "  1-tick async raycast slip drift: %.4f m\n"
        "  P2P input-only remote AC error : %.2f m\n"
        "  OVRP v1 snapshot max error     : %.6f m\n",
        rep.simulated_ticks,
        rep.ideal_fixed_dt_drift_m,
        rep.wallclock_dt_jitter_drift_m,
        rep.wallclock_countdown_tick_skew,
        rep.tier_60_vs_90hz_drift_m,
        rep.tier_60_vs_120hz_drift_m,
        rep.async_raycast_1tick_slip_drift_m,
        rep.p2p_input_only_remote_pos_error_m,
        rep.snapshot_telemetry_max_error_m);

    assert(rep.ideal_fixed_dt_drift_m == 0.0f);
    assert(rep.wallclock_dt_jitter_drift_m > 0.01f);
    assert(rep.tier_60_vs_90hz_drift_m > 0.05f && std::isfinite(rep.tier_60_vs_90hz_drift_m));
    assert(rep.tier_60_vs_120hz_drift_m > 0.05f && std::isfinite(rep.tier_60_vs_120hz_drift_m));
    assert(rep.async_raycast_1tick_slip_drift_m > 0.01f);
    assert(rep.p2p_input_only_remote_pos_error_m > 25.0f);
    assert(rep.snapshot_telemetry_max_error_m == 0.0f);
    assert(rep.requires_entity_transform_snapshots);
}

static void test_ovrp_roundtrip_seeking_jsonl_and_corruption()
{
    acv::SortieSessionMeta meta{};
    meta.title             = acv::SortieTitleId::Acvd;
    meta.mode              = acv::SortieSessionMode::FreeBattleP2P;
    meta.target_vblank_mhz = 90000u;
    meta.keyframe_interval = 60u;
    meta.start_unix_sec    = 1798600000ull;
    meta.sku_serial        = "BLUS31194";
    meta.sku_version       = "01.02";
    meta.pilot_tag         = "Raven_01";
    meta.scene_tag         = "FreeBattle_Fortress";

    const auto ticks = build_synthetic_sortie(600u);
    std::vector<uint8_t> stream;
    std::string err;
    assert(acv::encode_sortie_telemetry_stream(meta, ticks, &stream, &err));
    assert(err.empty());

    /* Verify compact storage budget: 600 ticks (10s, 4 entities) must stay well under 140 KB
     * (< 4.2 MB extrapolated for a full 5-minute 60 Hz PvP sortie). */
    std::printf("OVRP v1 encoded 600-tick 4-entity sortie -> %zu bytes (%.2f bytes/tick)\n",
                stream.size(), static_cast<double>(stream.size()) / 600.0);
    assert(stream.size() < 140000u);

    acv::SortieSessionMeta dec_meta{};
    std::vector<acv::SortieTelemetryTick> dec_ticks;
    std::vector<uint32_t> keyframes;
    assert(acv::decode_sortie_telemetry_stream(stream, &dec_meta, &dec_ticks, &keyframes, &err));
    assert(dec_meta.title == meta.title);
    assert(dec_meta.mode == meta.mode);
    assert(dec_meta.target_vblank_mhz == meta.target_vblank_mhz);
    assert(dec_meta.keyframe_interval == meta.keyframe_interval);
    assert(dec_meta.sku_serial == "BLUS31194" && dec_meta.sku_version == "01.02");
    assert(dec_meta.pilot_tag == "Raven_01" && dec_meta.scene_tag == "FreeBattle_Fortress");
    assert(dec_ticks == ticks);
    /* 10 periodic keyframes (0, 60, ..., 540); tick 420 is already aligned to 60 */
    assert(keyframes.size() == 10u && keyframes[0] == 0u && keyframes[7] == 420u);

    /* O(keyframe_interval) random-access seeking across boundaries */
    for (uint32_t target : { 0u, 1u, 59u, 60u, 61u, 102u, 120u, 333u, 419u, 420u, 421u, 599u }) {
        acv::SortieTelemetryTick sought{};
        assert(acv::seek_sortie_telemetry_tick(stream, target, &sought, &err));
        assert(sought == ticks[target]);
    }
    acv::SortieTelemetryTick bad_seek{};
    assert(!acv::seek_sortie_telemetry_tick(stream, 600u, &bad_seek, &err));

    /* JSONL exporter produces 1 session line + N tick lines */
    const std::string jsonl = acv::export_sortie_telemetry_jsonl(meta, std::span<const acv::SortieTelemetryTick>(ticks.data(), 5u));
    size_t lines = 0u;
    for (char c : jsonl) {
        if (c == '\n') ++lines;
    }
    assert(lines == 6u);
    assert(jsonl.find("\"format\":\"OVRP\"") != std::string::npos);
    assert(jsonl.find("\"title\":\"acvd\"") != std::string::npos);
    assert(jsonl.find("\"tick\":4") != std::string::npos);

    /* Streaming SortieTelemetryRecorder file round-trip + size-cap enforcement */
    const fs::path tmp_dir = fs::temp_directory_path() / "overedv_test_sortie_telemetry_59";
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    fs::create_directories(tmp_dir, ec);
    const fs::path ovrep_path = tmp_dir / "prototype_capture.ovrep";
    {
        acv::SortieTelemetryRecorder rec;
        assert(rec.open(ovrep_path, meta, acv::kDefaultMaxTelemetryFileBytes, &err));
        for (const auto& t : ticks) {
            assert(rec.append_tick(t, &err));
        }
        assert(rec.ticks_written() == 600u && !rec.size_capped());
        rec.close();
    }
    std::vector<uint8_t> disk_bytes;
    {
        std::ifstream in(ovrep_path, std::ios::binary);
        disk_bytes.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }
    assert(disk_bytes == stream);

    /* Size-capped recorder stops cleanly at chunk boundary while leaving a valid decodable file */
    const fs::path capped_path = tmp_dir / "capped.ovrep";
    {
        acv::SortieTelemetryRecorder rec;
        assert(rec.open(capped_path, meta, 4096u, &err));
        for (const auto& t : ticks) {
            assert(rec.append_tick(t, &err));
        }
        assert(rec.size_capped() && rec.ticks_written() > 0u && rec.bytes_written() <= 4096u);
        rec.close();
    }
    {
        std::ifstream in(capped_path, std::ios::binary);
        std::vector<uint8_t> cb((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        acv::SortieSessionMeta cm{};
        std::vector<acv::SortieTelemetryTick> ct;
        assert(acv::decode_sortie_telemetry_stream(cb, &cm, &ct, nullptr, &err));
        assert(!ct.empty());
    }
    fs::remove_all(tmp_dir, ec);

    /* Deterministic binary corruption & truncation fuzzing */
    std::mt19937 rng(59059u);
    for (int n = 0; n < 80; ++n) {
        auto mutated = stream;
        const size_t pos = static_cast<size_t>(rng()) % mutated.size();
        mutated[pos] ^= static_cast<uint8_t>(1u << (n & 7));
        acv::SortieSessionMeta m_out{};
        std::vector<acv::SortieTelemetryTick> t_out;
        assert(!acv::decode_sortie_telemetry_stream(mutated, &m_out, &t_out, nullptr, &err));
        assert(!err.empty());
    }
    for (size_t cut : { size_t(0), size_t(4), size_t(12), size_t(31), stream.size() - 1u, stream.size() - 7u }) {
        acv::SortieSessionMeta m_out{};
        std::vector<acv::SortieTelemetryTick> t_out;
        assert(!acv::decode_sortie_telemetry_stream(
            std::span<const uint8_t>(stream.data(), cut), &m_out, &t_out, nullptr, &err));
    }
}

int main()
{
    std::printf("Running OveredV Simulation Determinism Audit & Sortie Telemetry tests (#59)...\n");
    test_determinism_audit_findings();
    test_ovrp_roundtrip_seeking_jsonl_and_corruption();
    std::printf("ALL SORTIE TELEMETRY & DETERMINISM SPIKE TESTS PASSED!\n");
    return 0;
}
