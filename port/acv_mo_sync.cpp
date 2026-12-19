#include "acv_mo_sync.h"
#include "overed_title.h"

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#ifndef ACV_MO_SYNC_UNIT_TEST
extern "C" {
extern uint8_t* vm_base;
extern uint32_t ppu_vm_size;
extern void (*g_fs_stat_hook)(const char* guest_path);
extern void (*g_fs_pre_open_hook)(const char* guest_path);
}
#endif

namespace acv {

namespace {

/* Title-specific MO_Mgr addresses/offsets verified from EBOOT.elf:
 *   ACV  (BLUS30516 v01.03): g_MO_Mgr @ 0x02157EA0, command ring @ +0xA0.
 *   ACVD (BLUS31194 v01.02): g_MO_Mgr @ 0x02235D64, command ring @ +0x98.
 *   Both rings lay out: +0x2C buf_ptr, +0x30 cap, +0x34 read_pos, +0x38 write_pos,
 *   +0x3C unread, +0x40 peek_magic ("MOMS"). */
struct MoLayout {
    uint32_t mgr_ptr_ea;
    uint32_t ring_off;
};

inline MoLayout active_mo_layout()
{
    if (overed::active_title_from_env() == overed::TitleId::Acvd) {
        return { 0x02235D64u, 0x98u };
    }
    return { 0x02157EA0u, 0xA0u };
}

constexpr uint32_t kGuestMinPtr      = 0x00010000u;
constexpr uint32_t kGuestMaxPtr      = 0xD0000000u;
constexpr uint32_t kRingMinCap       = 64u;
constexpr uint32_t kRingMaxCap       = 0x100000u;

inline uint32_t load_be32_atomic(const uint8_t* base, uint32_t ea)
{
    const uint8_t* ptr = base + ea;
    if ((reinterpret_cast<uintptr_t>(ptr) & 3u) == 0u) {
        uint32_t raw = 0u;
#if defined(_MSC_VER)
        /* On x86-64 MSVC, an aligned 32-bit volatile load is a single atomic
         * mov with acquire ordering, preventing torn word reads. */
        raw = *reinterpret_cast<const volatile uint32_t*>(ptr);
#else
        raw = __atomic_load_n(reinterpret_cast<const uint32_t*>(ptr), __ATOMIC_ACQUIRE);
#endif
        return ((raw & 0x000000FFu) << 24) |
               ((raw & 0x0000FF00u) << 8)  |
               ((raw & 0x00FF0000u) >> 8)  |
               ((raw & 0xFF000000u) >> 24);
    }
    const volatile uint8_t* p = ptr;
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
           static_cast<uint32_t>(p[3]);
}

inline bool is_valid_guest_ptr(uint32_t addr, uint32_t span, size_t vm_size)
{
    if (addr < kGuestMinPtr || addr >= kGuestMaxPtr) return false;
    if ((addr & 3u) != 0u) return false;
    const uint64_t end = static_cast<uint64_t>(addr) + static_cast<uint64_t>(span);
    return end <= static_cast<uint64_t>(vm_size);
}

} // namespace

bool mo_path_is_fev(const char* guest_path)
{
    if (!guest_path) return false;
    const size_t len = std::strlen(guest_path);
    if (len < 4u) return false;
    const char* ext = guest_path + (len - 4u);
    return ext[0] == '.' &&
           std::tolower(static_cast<unsigned char>(ext[1])) == 'f' &&
           std::tolower(static_cast<unsigned char>(ext[2])) == 'e' &&
           std::tolower(static_cast<unsigned char>(ext[3])) == 'v';
}

MoQueueState mo_read_queue_state(const uint8_t* vm, size_t vm_size)
{
    MoQueueState st{};
    const MoLayout lay = active_mo_layout();
    if (!vm || static_cast<uint64_t>(lay.mgr_ptr_ea) + 4ull > static_cast<uint64_t>(vm_size)) {
        return st;
    }

    std::atomic_thread_fence(std::memory_order_acquire);
    const uint32_t mo_mgr = load_be32_atomic(vm, lay.mgr_ptr_ea);
    if (!is_valid_guest_ptr(mo_mgr, lay.ring_off + 0x44u, vm_size)) {
        return st;
    }

    const uint32_t buf_ptr    = load_be32_atomic(vm, mo_mgr + lay.ring_off + 0x2Cu);
    const uint32_t cap        = load_be32_atomic(vm, mo_mgr + lay.ring_off + 0x30u);
    const uint32_t read_pos   = load_be32_atomic(vm, mo_mgr + lay.ring_off + 0x34u);
    const uint32_t write_pos  = load_be32_atomic(vm, mo_mgr + lay.ring_off + 0x38u);
    const uint32_t unread     = load_be32_atomic(vm, mo_mgr + lay.ring_off + 0x3Cu);
    const uint32_t peek_magic = load_be32_atomic(vm, mo_mgr + lay.ring_off + 0x40u);

    if (cap < kRingMinCap || cap > kRingMaxCap) return st;
    if (buf_ptr < kGuestMinPtr || buf_ptr >= kGuestMaxPtr) return st;
    if (read_pos >= cap || write_pos >= cap || unread > cap) return st;

    st.mo_mgr       = mo_mgr;
    st.buf_ptr      = buf_ptr;
    st.cap          = cap;
    st.read_pos     = read_pos;
    st.write_pos    = write_pos;
    st.unread_bytes = unread;
    st.peek_magic   = peek_magic;
    st.valid        = true;
    return st;
}

MoSyncResult mo_wait_queue_drained(const uint8_t* vm,
                                   size_t vm_size,
                                   MoSyncTracker& tracker,
                                   void (*sleep_ms_fn)(uint32_t),
                                   uint32_t max_wait_ms,
                                   uint32_t settle_ms)
{
    MoSyncResult res{};
    MoQueueState st = mo_read_queue_state(vm, vm_size);
    if (!st.valid) return res;

    res.checked        = true;
    res.initial_unread = st.unread_bytes;

    const bool first_or_new_mgr = (!tracker.initialized || tracker.last_mo_mgr != st.mo_mgr);
    bool queue_moved = first_or_new_mgr
        ? (st.read_pos != 0u || st.write_pos != 0u)
        : (st.read_pos != tracker.last_read_pos || st.write_pos != tracker.last_write_pos);

    auto drain_pending = [&]() {
        while (st.valid && (st.unread_bytes > 0u || st.peek_magic != 0u) && res.waited_ms < max_wait_ms) {
            res.saw_pending = true;
            if (sleep_ms_fn) sleep_ms_fn(1u);
            res.waited_ms += 1u;
            st = mo_read_queue_state(vm, vm_size);
        }
    };

    /* Loop until the ring buffer stays idle and unchanged across a full settle
     * interval, so any message arriving (even one that arrives and drains
     * mid-sleep) is completely drained and settled before MO_Mgr::LoadBank runs. */
    while (st.valid) {
        const bool pending_now = (st.unread_bytes > 0u || st.peek_magic != 0u);
        if (pending_now) {
            drain_pending();
            if (!st.valid) break;
            if (st.unread_bytes > 0u || st.peek_magic != 0u) {
                res.timed_out = true;
                break;
            }
            queue_moved = true;
        }
        if (!queue_moved || settle_ms == 0u) {
            break;
        }
        const uint32_t remain = (res.waited_ms < max_wait_ms) ? (max_wait_ms - res.waited_ms) : 0u;
        if (remain < settle_ms) {
            if (remain > 0u) {
                if (sleep_ms_fn) sleep_ms_fn(remain);
                res.waited_ms += remain;
                st = mo_read_queue_state(vm, vm_size);
            }
            res.timed_out = true;
            break;
        }

        const uint32_t prev_mgr   = st.mo_mgr;
        const uint32_t prev_read  = st.read_pos;
        const uint32_t prev_write = st.write_pos;

        if (sleep_ms_fn) sleep_ms_fn(settle_ms);
        res.waited_ms += settle_ms;
        st = mo_read_queue_state(vm, vm_size);
        if (!st.valid) break;

        const bool moved_during_settle =
            (st.mo_mgr != prev_mgr || st.read_pos != prev_read || st.write_pos != prev_write);
        if (st.unread_bytes > 0u || st.peek_magic != 0u || moved_during_settle) {
            queue_moved = true;
            continue;
        }

        res.settled = true;
        queue_moved = false;
        break;
    }

    if (st.valid) {
        if (st.unread_bytes > 0u || st.peek_magic != 0u) {
            res.timed_out = true;
        }
        res.final_unread = st.unread_bytes;
        if (!res.timed_out) {
            tracker.initialized    = true;
            tracker.last_mo_mgr    = st.mo_mgr;
            tracker.last_read_pos  = st.read_pos;
            tracker.last_write_pos = st.write_pos;
        }
    }
    return res;
}

#ifndef ACV_MO_SYNC_UNIT_TEST

namespace {

std::mutex    g_mo_sync_mu;
MoSyncTracker g_mo_sync_tracker{};

void (*g_prev_fs_stat_hook)(const char* guest_path) = nullptr;
void (*g_prev_fs_pre_open_hook)(const char* guest_path) = nullptr;

bool mo_sync_enabled()
{
    static const bool s_en = []() {
        const char* e = std::getenv("ACV_MO_FEV_SYNC");
        return !(e && e[0] == '0' && e[1] == '\0');
    }();
    return s_en;
}

bool mo_sync_trace_enabled()
{
    static const bool s_tr = []() {
        const char* e = std::getenv("ACV_MO_FEV_SYNC_TRACE");
        return (e && e[0] && e[0] != '0');
    }();
    return s_tr;
}

void host_sleep_ms(uint32_t ms)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

void mo_sync_on_fev_path(const char* guest_path)
{
    if (!mo_sync_enabled() || !vm_base || !mo_path_is_fev(guest_path)) {
        return;
    }

    /* ppu_vm_size == 0 denotes the full 4 GiB flat guest address space. */
    const size_t vm_sz = ppu_vm_size ? static_cast<size_t>(ppu_vm_size) : static_cast<size_t>(0x100000000ull);

    MoSyncTracker local_tracker{};
    {
        std::lock_guard<std::mutex> lk(g_mo_sync_mu);
        local_tracker = g_mo_sync_tracker;
    }

    const MoSyncResult res = mo_wait_queue_drained(vm_base, vm_sz, local_tracker, host_sleep_ms);

    if (res.checked) {
        std::lock_guard<std::mutex> lk(g_mo_sync_mu);
        g_mo_sync_tracker = local_tracker;
    }

    if ((res.saw_pending || res.timed_out || mo_sync_trace_enabled()) && res.checked) {
        static std::atomic<uint32_t> s_logs{0};
        const uint32_t n = s_logs.fetch_add(1u, std::memory_order_relaxed);
        if (n < 32u || mo_sync_trace_enabled()) {
            std::fprintf(stderr,
                         "[acv-mo-sync] path='%s' waited=%ums unread=%u->%u pending=%d settled=%d timeout=%d\n",
                         guest_path ? guest_path : "",
                         res.waited_ms, res.initial_unread, res.final_unread,
                         res.saw_pending ? 1 : 0, res.settled ? 1 : 0, res.timed_out ? 1 : 0);
        }
    }
}

void on_fs_stat(const char* guest_path)
{
    if (g_prev_fs_stat_hook) g_prev_fs_stat_hook(guest_path);
    mo_sync_on_fev_path(guest_path);
}

void on_fs_pre_open(const char* guest_path)
{
    if (g_prev_fs_pre_open_hook) g_prev_fs_pre_open_hook(guest_path);
    mo_sync_on_fev_path(guest_path);
}

} // namespace

void mo_sync_install_hooks()
{
    static bool s_installed = false;
    if (s_installed) return;
    s_installed = true;

    g_prev_fs_stat_hook     = g_fs_stat_hook;
    g_fs_stat_hook          = on_fs_stat;
    g_prev_fs_pre_open_hook = g_fs_pre_open_hook;
    g_fs_pre_open_hook      = on_fs_pre_open;
}

#endif // ACV_MO_SYNC_UNIT_TEST

} // namespace acv
