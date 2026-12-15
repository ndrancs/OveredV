#pragma once

#include <cstdint>

namespace acv {

/* Pure flip-mode remapping helper (unit-tested standalone):
 * When fps60_active is true, converts ACV's 30 FPS flip mode (2 VBlanks)
 * into 60 FPS (1 VBlank). All other modes (native 60 FPS = 1, 20 FPS = 3,
 * 15 FPS = 4, unlocked HSYNC = 5) are passed through untouched. */
int32_t fps_remap_flip_mode(int32_t requested_mode, bool fps60_active);

/* Pure live-override helper for Flip(): returns the desired VBlank interval
 * (1 or 2) when the controller's native mode is 2 (30 FPS), or 0 when the
 * controller should not be overridden (e.g. menus already running at native 60 FPS). */
uint32_t fps_effective_vblank_interval(int32_t native_mode, bool fps60_active);

/* Per-instance flip controller tracker (unit-tested standalone) so switching between
 * multiple controller instances never loses an overridden instance's native 30 FPS cadence. */
struct FpsControllerTracker {
    static constexpr int kMaxControllers = 16;
    struct Entry {
        uint32_t obj_va       = 0u;
        int32_t  native_mode  = 0;
        bool     used         = false;
        bool     overridden   = false;
    };
    Entry entries[kMaxControllers]{};

    int32_t on_set_flip_mode(uint32_t obj_va, int32_t requested_mode, bool fps60_active);
    /* Returns desired VBlank interval (1 or 2) to write when native_mode == 2, or 0 for no change. */
    uint32_t on_flip(uint32_t obj_va, uint32_t current_interval, bool fps60_active,
                     int32_t* out_native_mode = nullptr);

private:
    Entry* find_or_alloc(uint32_t obj_va);
};

/* Rolling frame-time & FPS telemetry snapshot for the on-screen performance monitor. */
struct FpsTelemetry {
    static constexpr int kGraphSamples = 60;
    float frametime_ms      = 0.0f; /* rolling ~0.5s average frame time (ms) */
    float frametime_last_ms = 0.0f; /* most recent frame delta (ms) */
    float frametime_max_ms  = 0.0f; /* peak frame time in the visible graph window (ms) */
    float fps               = 0.0f; /* rolling ~0.5s average FPS */
    float fps_1pct_low      = 0.0f; /* 1% low FPS across recent 120-frame window */
    float history_ms[kGraphSamples]{}; /* oldest..newest frame times (ms) */
    int   history_count     = 0;    /* 0..kGraphSamples */
    bool  valid             = false;
};

/* Pure deterministic frame-time accumulator (unit-tested standalone). */
struct FpsTelemetryTracker {
    static constexpr int kWindowSamples = 120;
    float    samples_ms[kWindowSamples]{};
    int      head    = 0; /* next write index */
    int      count   = 0; /* 0..kWindowSamples */
    uint64_t last_us = 0;

    void         record(uint64_t now_us);
    FpsTelemetry snapshot() const;
    void         reset();
};

/* Exact 30 FPS equivalent explicit-Euler vertical air drag coefficient for
 * AcMoveCtrl::VerticalIntegrate (func_00A847C4 loc_00A84B14).
 * At 30 FPS (dt*60 = 2.0), one frame multiplies vy by max(0, 1 - 2c).
 * At 60 FPS (dt*60 = 1.0), two frames multiply by (1 - c_eff)^2; solving
 * (1 - c_eff * dt * 60)^((1/30)/dt) = max(0, 1 - 2c) restores exact 30 FPS
 * vertical damping during upward/negative-accel kicks. */
float fps_equivalent_euler_drag_60(float c, float dt);

/* Per-DamageObj 30 Hz frame-delay pacer (unit-tested standalone) for
 * DamageObj::Update (func_00C895E0), which decrements *(int8_t*)(obj + 0x29A)
 * by 1 per frame with no dt (arming kick/attack hitshapes in 33 ms instead of
 * 67 ms at 60 FPS). */
struct FpsDamageDelayTracker {
    static constexpr int kMaxObjects = 128;
    struct Entry {
        uint32_t obj_va   = 0u;
        float    accum    = 0.0f;
        uint32_t last_gen = 0u;
        bool     used     = false;
    };
    Entry    entries[kMaxObjects]{};
    uint32_t gen = 0u;

    /* Returns true when this 60 Hz tick should suppress the raw per-frame
     * decrement of *(obj + 0x29A) so the countdown advances at 30 Hz. */
    bool should_suppress_decrement(uint32_t obj_va, int8_t cur_delay, float dt, bool fps60_active);
    void on_completed(uint32_t obj_va);
    void reset();
};

/* Install PPU hooks on flip controllers + offline 60 FPS kick physics/hitbox
 * fixes via ppu_register_function(). Call from ps3_title_options_init(). */
void fps_install_hooks();

/* Record one presented frame timestamp (call once per present from the overlay/present path). */
void         fps_record_present_frame();
FpsTelemetry fps_get_telemetry();

/* Update 60 FPS mode live (thread-safe; clamped to 30 FPS when online-locked). */
void fps_set_60fps(bool enabled);
void fps_set_online_locked(bool locked);
bool fps_is_online_locked();

bool    fps_is_60fps_active();
float   fps_get_measured_fps();
int32_t fps_get_native_mode();

} // namespace acv
