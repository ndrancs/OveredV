#include "acv_social.h"
#include "acv_config.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>

#ifndef _WIN32
#  include <fcntl.h>
#  include <unistd.h>
#else
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

#ifndef ACV_SOCIAL_UNIT_TEST
#  include "np_psnr.h"
#  include "rpcn/np_rpcn.h"
#  include "sceNpBasic.h"
#  include "sceNpMatching2.h"
#endif

namespace fs = std::filesystem;

namespace acv {

namespace {

constexpr size_t kMaxFriends = 100;
constexpr size_t kMaxBlocked = 100;
constexpr size_t kMaxRecent  = 24;
constexpr size_t kMaxInvites = 16;
constexpr size_t kMaxToastQueue = 8;
constexpr uint64_t kToastDurationMs = 7500ull;

std::string to_lower_ascii(const std::string& s)
{
    std::string out = s;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string trim_ascii(const std::string& s)
{
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) b++;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) e--;
    return s.substr(b, e - b);
}

uint64_t now_ms()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

uint32_t read_be32(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
           static_cast<uint32_t>(p[3]);
}

uint64_t read_be64(const uint8_t* p)
{
    return (static_cast<uint64_t>(read_be32(p)) << 32) | read_be32(p + 4);
}

void write_be64(uint8_t* p, uint64_t v)
{
    for (int i = 7; i >= 0; --i) {
        p[i] = static_cast<uint8_t>(v & 0xFFu);
        v >>= 8;
    }
}

void write_be16(uint8_t* p, uint16_t v)
{
    p[0] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[1] = static_cast<uint8_t>(v & 0xFFu);
}

std::string read_fixed16(const uint8_t* p)
{
    size_t n = 0;
    while (n < 16 && p[n] != '\0') n++;
    return std::string(reinterpret_cast<const char*>(p), n);
}

#ifdef _WIN32
std::wstring utf8_to_wide_soc(const std::string& s)
{
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}
fs::path u8_path(const std::string& s) { return fs::path(utf8_to_wide_soc(s)); }
#else
fs::path u8_path(const std::string& s) { return fs::path(s); }
#endif

struct QueuedToast {
    SocialToastKind kind = SocialToastKind::None;
    std::string     title;
    std::string     detail;
};

struct SocialState {
    std::mutex mu;
    std::string ini_path;
    std::string self_id;

    std::vector<std::string> friends;
    std::vector<std::string> friend_requests;
    std::vector<std::string> toasted_friend_requests;
    std::vector<std::string> blocked;
    std::vector<std::string> recent;
    std::unordered_map<std::string, PilotPresenceInfo> presence_by_lower;

    SocialRoomSnapshot room;
    std::vector<SocialInvite> invites;

    PendingNpGuiEvent    pending_gui;
    PendingNpGuiKind     active_gui_kind = PendingNpGuiKind::None;
    std::vector<uint8_t> pending_invite_payload;
    void               (*wake_overlay_cb)(void) = nullptr;

    SocialToastKind          toast_kind = SocialToastKind::None;
    std::string              toast_title;
    std::string              toast_detail;
    uint64_t                 toast_until_ms = 0;
    std::deque<QueuedToast>  toast_queue;
    size_t                   unread_invites = 0;
    size_t                   unread_friend_requests = 0;

    std::string last_feedback;
    bool        last_feedback_err = false;

    uint64_t    last_presence_query_ms = 0;
    bool        presence_dirty = true;
    bool        hooks_installed = false;

    /* Fast HUD / render-thread caches: NEVER locked across network or disk I/O. */
    std::atomic<bool>     has_pending_gui{false};
    std::atomic<bool>     overlay_open{false};
    std::atomic<uint64_t> hud_toast_until_ms{0};
    std::atomic<size_t>   hud_unread_total{0};
    std::atomic<bool>     hud_psnr_connected{false};

    std::mutex      net_mu;
    SocialNetStatus cached_net;

    /* Background social/presence poller (keeps blocking TLS/RLOCK/disk I/O off RSX Submit thread). */
    std::mutex              worker_mu;
    std::condition_variable worker_cv;
    std::thread             worker_thread;
    bool                    worker_started = false;
    bool                    worker_stop = false;
};

SocialState g_soc;

void publish_hud_atomics_locked()
{
    const size_t ui = std::min(g_soc.unread_invites, g_soc.invites.size());
    const size_t ur = std::min(g_soc.unread_friend_requests, g_soc.friend_requests.size());
    g_soc.hud_unread_total.store(ui + ur, std::memory_order_release);
    const uint64_t until = (!g_soc.toast_title.empty() || !g_soc.toast_queue.empty())
                               ? (g_soc.toast_until_ms ? g_soc.toast_until_ms : ~0ull)
                               : 0ull;
    g_soc.hud_toast_until_ms.store(until, std::memory_order_release);
}

bool contains_ci(const std::vector<std::string>& v, const std::string& id)
{
    const std::string lo = to_lower_ascii(id);
    for (const auto& s : v) {
        if (to_lower_ascii(s) == lo) return true;
    }
    return false;
}

bool erase_ci(std::vector<std::string>& v, const std::string& id)
{
    const std::string lo = to_lower_ascii(id);
    for (auto it = v.begin(); it != v.end(); ++it) {
        if (to_lower_ascii(*it) == lo) {
            v.erase(it);
            return true;
        }
    }
    return false;
}

void save_locked()
{
    if (g_soc.ini_path.empty()) return;
    std::error_code ec;
    fs::path p = u8_path(g_soc.ini_path);
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);

    std::ostringstream oss;
    oss << "# OveredV local social lists (friends, blocked, recent pilots)\n";
    oss << "[friends]\n";
    for (const auto& s : g_soc.friends) oss << s << "\n";
    oss << "[blocked]\n";
    for (const auto& s : g_soc.blocked) oss << s << "\n";
    oss << "[recent]\n";
    for (const auto& s : g_soc.recent) oss << s << "\n";
    const std::string data = oss.str();

    const std::string tmp = g_soc.ini_path + ".tmp";
#ifndef _WIN32
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return;
    size_t off = 0;
    bool ok = true;
    while (off < data.size()) {
        ssize_t n = write(fd, data.data() + off, data.size() - off);
        if (n <= 0) { ok = false; break; }
        off += static_cast<size_t>(n);
    }
    if (ok && fsync(fd) == 0 && close(fd) == 0) {
        rename(tmp.c_str(), g_soc.ini_path.c_str());
    } else {
        close(fd);
        unlink(tmp.c_str());
    }
#else
    std::wstring tmp_w = utf8_to_wide_soc(tmp);
    std::wstring dst_w = utf8_to_wide_soc(g_soc.ini_path);
    HANDLE h = CreateFileW(tmp_w.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    BOOL ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) &&
              written == static_cast<DWORD>(data.size()) && FlushFileBuffers(h);
    CloseHandle(h);
    if (ok) MoveFileExW(tmp_w.c_str(), dst_w.c_str(), MOVEFILE_REPLACE_EXISTING);
    else DeleteFileW(tmp_w.c_str());
#endif
}

void load_locked()
{
    g_soc.friends.clear();
    g_soc.blocked.clear();
    g_soc.recent.clear();
    if (g_soc.ini_path.empty()) return;

    std::ifstream in(u8_path(g_soc.ini_path));
    if (!in.is_open()) return;

    int sec = 0; // 1=friends, 2=blocked, 3=recent
    std::string line;
    while (std::getline(in, line)) {
        std::string t = trim_ascii(line);
        if (t.empty() || t[0] == '#' || t[0] == ';') continue;
        if (t == "[friends]") { sec = 1; continue; }
        if (t == "[blocked]") { sec = 2; continue; }
        if (t == "[recent]")  { sec = 3; continue; }
        if (t[0] == '[')      { sec = 0; continue; }
        if (!validate_online_id(t)) continue;
        if (sec == 1 && g_soc.friends.size() < kMaxFriends && !contains_ci(g_soc.friends, t)) {
            g_soc.friends.push_back(t);
        } else if (sec == 2 && g_soc.blocked.size() < kMaxBlocked && !contains_ci(g_soc.blocked, t)) {
            g_soc.blocked.push_back(t);
        } else if (sec == 3 && g_soc.recent.size() < kMaxRecent && !contains_ci(g_soc.recent, t)) {
            g_soc.recent.push_back(t);
        }
    }
}

void record_recent_locked(const std::string& id)
{
    if (!validate_online_id(id)) return;
    if (!g_soc.self_id.empty() && to_lower_ascii(id) == to_lower_ascii(g_soc.self_id)) return;
    erase_ci(g_soc.recent, id);
    g_soc.recent.insert(g_soc.recent.begin(), id);
    if (g_soc.recent.size() > kMaxRecent) g_soc.recent.resize(kMaxRecent);
}

void advance_toast_locked(uint64_t now)
{
    if (now < g_soc.toast_until_ms && !g_soc.toast_title.empty()) return;
    if (!g_soc.toast_queue.empty()) {
        QueuedToast next = std::move(g_soc.toast_queue.front());
        g_soc.toast_queue.pop_front();
        g_soc.toast_kind = next.kind;
        g_soc.toast_title = std::move(next.title);
        g_soc.toast_detail = std::move(next.detail);
        g_soc.toast_until_ms = now + kToastDurationMs;
    } else {
        g_soc.toast_kind = SocialToastKind::None;
        g_soc.toast_title.clear();
        g_soc.toast_detail.clear();
        g_soc.toast_until_ms = 0;
    }
    publish_hud_atomics_locked();
}

void enqueue_toast_locked(SocialToastKind kind, const std::string& title, const std::string& detail, uint64_t now)
{
    advance_toast_locked(now);
    if (now < g_soc.toast_until_ms && !g_soc.toast_title.empty()) {
        // Deduplicate against currently visible toast or already-queued entries.
        if (g_soc.toast_kind == kind && g_soc.toast_title == title && g_soc.toast_detail == detail) return;
        for (const auto& q : g_soc.toast_queue) {
            if (q.kind == kind && q.title == title && q.detail == detail) return;
        }
        if (g_soc.toast_queue.size() < kMaxToastQueue) {
            g_soc.toast_queue.push_back({kind, title, detail});
        }
        publish_hud_atomics_locked();
        return;
    }
    g_soc.toast_kind = kind;
    g_soc.toast_title = title;
    g_soc.toast_detail = detail;
    g_soc.toast_until_ms = now + kToastDurationMs;
    publish_hud_atomics_locked();
}

#ifndef ACV_SOCIAL_UNIT_TEST
void on_np_profile_gui(const char* online_id)
{
    void (*wake_cb)(void) = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_soc.mu);
        std::string id = online_id ? trim_ascii(online_id) : "";
        if (!id.empty() && validate_online_id(id)) {
            record_recent_locked(id);
            save_locked();
        }
        g_soc.pending_gui.kind = PendingNpGuiKind::Profile;
        g_soc.pending_gui.target_online_id = id;
        g_soc.pending_gui.room_id = g_soc.room.room_id;
        g_soc.has_pending_gui.store(true, std::memory_order_release);
        g_soc.active_gui_kind = PendingNpGuiKind::Profile;
        g_soc.presence_dirty = true;
        wake_cb = g_soc.wake_overlay_cb;
    }
    if (wake_cb) wake_cb();
}

void on_np_invite_gui(const NpGuiInviteRequest* req)
{
    void (*wake_cb)(void) = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_soc.mu);
        g_soc.pending_gui.kind = PendingNpGuiKind::Invite;
        g_soc.pending_gui.target_online_id.clear();
        g_soc.pending_gui.room_id = (req && req->room_id) ? req->room_id : g_soc.room.room_id;
        g_soc.has_pending_gui.store(true, std::memory_order_release);
        g_soc.pending_invite_payload.clear();
        if (req && req->data_size > 0) {
            const size_t n = std::min<size_t>(req->data_size, sizeof(req->data));
            g_soc.pending_invite_payload.assign(req->data, req->data + n);
        }
        g_soc.active_gui_kind = PendingNpGuiKind::Invite;
        g_soc.presence_dirty = true;
        wake_cb = g_soc.wake_overlay_cb;
    }
    if (wake_cb) wake_cb();
}

int provider_friend_count()
{
    std::lock_guard<std::mutex> lk(g_soc.mu);
    return static_cast<int>(g_soc.friends.size());
}

int provider_friend_entry(u32 index, char out_name[17], u32* out_status)
{
    std::lock_guard<std::mutex> lk(g_soc.mu);
    if (index >= g_soc.friends.size()) return 0;
    const std::string& id = g_soc.friends[index];
    std::memset(out_name, 0, 17);
    std::strncpy(out_name, id.c_str(), 16);
    if (out_status) {
        auto it = g_soc.presence_by_lower.find(to_lower_ascii(id));
        *out_status = (it != g_soc.presence_by_lower.end() &&
                       it->second.status != PilotPresenceStatus::Offline) ? 1u : 0u;
    }
    return 1;
}

int provider_block_count()
{
    std::lock_guard<std::mutex> lk(g_soc.mu);
    return static_cast<int>(g_soc.blocked.size());
}

int provider_block_entry(u32 index, char out_name[17], u32* out_status)
{
    std::lock_guard<std::mutex> lk(g_soc.mu);
    if (index >= g_soc.blocked.size()) return 0;
    const std::string& id = g_soc.blocked[index];
    std::memset(out_name, 0, 17);
    std::strncpy(out_name, id.c_str(), 16);
    if (out_status) *out_status = 0;
    return 1;
}

void provider_block_add(const char* online_id)
{
    if (!online_id || !*online_id) return;
    social_block_pilot(online_id);
}

void on_presence_reply(void* /*user*/, const psnr_msg* reply)
{
    if (!reply || reply->type != PSNR_PRESENCE_LIST || !reply->data) return;
    std::vector<PilotPresenceInfo> parsed;
    if (!social_parse_presence_reply(reply->data, reply->len, parsed)) return;
    std::lock_guard<std::mutex> lk(g_soc.mu);
    for (auto& info : parsed) {
        g_soc.presence_by_lower[to_lower_ascii(info.online_id)] = std::move(info);
    }
}

void on_send_invite_reply(void* user, const psnr_msg* reply)
{
    std::unique_ptr<std::string> target(static_cast<std::string*>(user));
    std::lock_guard<std::mutex> lk(g_soc.mu);
    const std::string name = target ? *target : "pilot";
    if (reply && reply->type == PSNR_OK) {
        g_soc.last_feedback = "Invite sent to " + name + "!";
        g_soc.last_feedback_err = false;
    } else if (reply && reply->type == PSNR_ERROR && reply->len >= 4) {
        uint32_t code = read_be32(reply->data);
        if (code == PSNR_E_NOT_FOUND) {
            g_soc.last_feedback = name + " is currently offline";
        } else if (code == PSNR_E_NOT_IN_ROOM) {
            g_soc.last_feedback = "Create or join a room before inviting";
        } else {
            g_soc.last_feedback = "Invite failed (server error " + std::to_string(code) + ")";
        }
        g_soc.last_feedback_err = true;
    } else {
        g_soc.last_feedback = "Invite failed (server disconnected)";
        g_soc.last_feedback_err = true;
    }
}

void on_psnr_invite_push(const psnr_msg* push)
{
    if (!push || push->type != PSNR_INVITE_RECEIVED || !push->data) return;
    social_receive_invite_wire(push->data, push->len);
}
#endif

} // namespace

void social_init(const std::string& gamedata_dir, const std::string& self_online_id)
{
    std::lock_guard<std::mutex> lk(g_soc.mu);
    if (!gamedata_dir.empty()) {
        g_soc.ini_path = gamedata_dir + "/social.ini";
    } else {
        g_soc.ini_path.clear();
    }
    g_soc.self_id = self_online_id;
    g_soc.friend_requests.clear();
    g_soc.toasted_friend_requests.clear();
    g_soc.presence_by_lower.clear();
    g_soc.invites.clear();
    g_soc.pending_gui = {};
    g_soc.pending_invite_payload.clear();
    g_soc.active_gui_kind = PendingNpGuiKind::None;
    g_soc.toast_kind = SocialToastKind::None;
    g_soc.toast_title.clear();
    g_soc.toast_detail.clear();
    g_soc.toast_until_ms = 0;
    g_soc.toast_queue.clear();
    g_soc.unread_invites = 0;
    g_soc.unread_friend_requests = 0;
    g_soc.last_feedback.clear();
    g_soc.last_feedback_err = false;
    g_soc.presence_dirty = true;
    load_locked();

#ifndef ACV_SOCIAL_UNIT_TEST
    if (!g_soc.hooks_installed) {
        np_social_set_friend_provider(provider_friend_count, provider_friend_entry);
        np_social_set_block_provider(provider_block_count, provider_block_entry, provider_block_add);
        np_psnr_on_invite(on_psnr_invite_push);
        g_soc.hooks_installed = true;
    }
#endif
}

void social_enable_gui_hooks(void (*wake_overlay_cb)(void))
{
#ifndef ACV_SOCIAL_UNIT_TEST
    std::lock_guard<std::mutex> lk(g_soc.mu);
    g_soc.wake_overlay_cb = wake_overlay_cb;
    np_gui_set_profile_hook(on_np_profile_gui);
    np_gui_set_invite_hook(on_np_invite_gui);
#else
    (void)wake_overlay_cb;
#endif
}

void social_set_self_online_id(const std::string& self_online_id)
{
    std::lock_guard<std::mutex> lk(g_soc.mu);
    g_soc.self_id = self_online_id;
}

bool social_add_friend(const std::string& online_id, std::string* err)
{
    std::string id = trim_ascii(online_id);
    if (!validate_online_id(id, err)) return false;
    std::lock_guard<std::mutex> lk(g_soc.mu);
    if (!g_soc.self_id.empty() && to_lower_ascii(id) == to_lower_ascii(g_soc.self_id)) {
        if (err) *err = "Cannot add yourself as a friend";
        return false;
    }
    if (contains_ci(g_soc.friends, id)) {
        if (err) *err = id + " is already in your friends list";
        return false;
    }
    if (g_soc.friends.size() >= kMaxFriends) {
        if (err) *err = "Friends list is full (max 100)";
        return false;
    }
    erase_ci(g_soc.blocked, id);
    erase_ci(g_soc.friend_requests, id);
    g_soc.friends.push_back(id);
    g_soc.presence_dirty = true;
    save_locked();
#ifndef ACV_SOCIAL_UNIT_TEST
    if (np_psnr_is_rpcn() && np_psnr_connected()) {
        np_rpcn_add_friend(id.c_str());
    }
#endif
    return true;
}

bool social_accept_friend_request(const std::string& online_id, std::string* err)
{
    std::string id = trim_ascii(online_id);
    if (!validate_online_id(id, err)) return false;
    std::lock_guard<std::mutex> lk(g_soc.mu);
    if (!g_soc.self_id.empty() && to_lower_ascii(id) == to_lower_ascii(g_soc.self_id)) {
        if (err) *err = "Cannot add yourself as a friend";
        return false;
    }
    erase_ci(g_soc.blocked, id);
    erase_ci(g_soc.friend_requests, id);
    if (!contains_ci(g_soc.friends, id)) {
        if (g_soc.friends.size() >= kMaxFriends) {
            if (err) *err = "Friends list is full (max 100)";
            return false;
        }
        g_soc.friends.push_back(id);
    }
    g_soc.presence_dirty = true;
    g_soc.last_feedback = "Accepted friend request from " + id;
    g_soc.last_feedback_err = false;
    save_locked();
#ifndef ACV_SOCIAL_UNIT_TEST
    if (np_psnr_is_rpcn() && np_psnr_connected()) {
        np_rpcn_add_friend(id.c_str());
    }
#endif
    return true;
}

bool social_decline_friend_request(const std::string& online_id)
{
    std::string id = trim_ascii(online_id);
    if (id.empty()) return false;
    std::lock_guard<std::mutex> lk(g_soc.mu);
    const bool had = erase_ci(g_soc.friend_requests, id);
    g_soc.last_feedback = "Declined friend request from " + id;
    g_soc.last_feedback_err = false;
#ifndef ACV_SOCIAL_UNIT_TEST
    if (np_psnr_is_rpcn() && np_psnr_connected()) {
        np_rpcn_remove_friend(id.c_str());
        return true;
    }
#endif
    return had;
}

bool social_remove_friend(const std::string& online_id)
{
    std::lock_guard<std::mutex> lk(g_soc.mu);
    if (!erase_ci(g_soc.friends, online_id)) return false;
    save_locked();
#ifndef ACV_SOCIAL_UNIT_TEST
    if (np_psnr_is_rpcn() && np_psnr_connected()) {
        np_rpcn_remove_friend(online_id.c_str());
    }
#endif
    return true;
}

bool social_is_friend(const std::string& online_id)
{
    std::lock_guard<std::mutex> lk(g_soc.mu);
    return contains_ci(g_soc.friends, online_id);
}

bool social_block_pilot(const std::string& online_id, std::string* err)
{
    std::string id = trim_ascii(online_id);
    if (!validate_online_id(id, err)) return false;
    std::lock_guard<std::mutex> lk(g_soc.mu);
    if (!g_soc.self_id.empty() && to_lower_ascii(id) == to_lower_ascii(g_soc.self_id)) {
        if (err) *err = "Cannot block yourself";
        return false;
    }
    erase_ci(g_soc.friends, id);
    if (!contains_ci(g_soc.blocked, id)) {
        if (g_soc.blocked.size() >= kMaxBlocked) {
            if (err) *err = "Block list is full (max 100)";
            return false;
        }
        g_soc.blocked.push_back(id);
    }
    save_locked();
    return true;
}

bool social_unblock_pilot(const std::string& online_id)
{
    std::lock_guard<std::mutex> lk(g_soc.mu);
    if (!erase_ci(g_soc.blocked, online_id)) return false;
    save_locked();
    return true;
}

bool social_is_blocked(const std::string& online_id)
{
    std::lock_guard<std::mutex> lk(g_soc.mu);
    return contains_ci(g_soc.blocked, online_id);
}

void social_record_recent(const std::string& online_id)
{
    std::lock_guard<std::mutex> lk(g_soc.mu);
    record_recent_locked(online_id);
    save_locked();
}

void social_request_presence_now()
{
    {
        std::lock_guard<std::mutex> lk(g_soc.mu);
        g_soc.presence_dirty = true;
    }
    g_soc.worker_cv.notify_one();
}

void social_mark_notifications_read()
{
    std::lock_guard<std::mutex> lk(g_soc.mu);
    g_soc.unread_invites = 0;
    g_soc.unread_friend_requests = 0;
    publish_hud_atomics_locked();
}

bool social_receive_invite_wire(const uint8_t* data, size_t len)
{
    SocialInvite inv;
    if (!social_parse_invite_push(data, len, inv)) return false;
    inv.received_ms = now_ms();

    std::lock_guard<std::mutex> lk(g_soc.mu);
    if (contains_ci(g_soc.blocked, inv.from_name)) return false;
    record_recent_locked(inv.from_name);
    save_locked();

    // Deduplicate same sender + room
    for (auto it = g_soc.invites.begin(); it != g_soc.invites.end(); ++it) {
        if (to_lower_ascii(it->from_name) == to_lower_ascii(inv.from_name) && it->room_id == inv.room_id) {
            g_soc.invites.erase(it);
            break;
        }
    }
    g_soc.invites.insert(g_soc.invites.begin(), inv);
    if (g_soc.invites.size() > kMaxInvites) g_soc.invites.resize(kMaxInvites);
    if (g_soc.unread_invites < g_soc.invites.size()) g_soc.unread_invites++;

    char detail[96];
    std::snprintf(detail, sizeof(detail), "Room #%llu (%u/%u)",
                  static_cast<unsigned long long>(inv.room_id),
                  static_cast<unsigned>(inv.cur_players),
                  static_cast<unsigned>(inv.max_players));
    enqueue_toast_locked(SocialToastKind::RoomInvite, "ROOM INVITE FROM " + inv.from_name, detail, inv.received_ms);
    std::printf("[social] invite received from %s for room #%llu (%u/%u, %zuB payload)\n",
                inv.from_name.c_str(), static_cast<unsigned long long>(inv.room_id),
                static_cast<unsigned>(inv.cur_players), static_cast<unsigned>(inv.max_players),
                inv.payload.size());
    return true;
}

#ifndef ACV_SOCIAL_UNIT_TEST
void social_poll_once_bg()
{
    /* Run ALL blocking/locked network queries (sceNpMatching2 LOCK, np_rpcn RLOCK,
     * TLS presence RPCs) OFF the RSX Submit thread and OUTSIDE g_soc.mu. */
    SocialNetStatus nst;
    nst.enabled = (np_rpcn_enabled() != 0);
    if (nst.enabled) {
        np_rpcn_net_status raw{};
        np_rpcn_get_net_status(&raw);
        nst.connected     = (raw.connected != 0);
        nst.reconnecting  = (raw.reconnecting != 0);
        nst.link_suspect  = (raw.link_suspect != 0);
        nst.rtt_ms        = raw.rtt_ms;
        nst.reply_age_ms  = raw.reply_age_ms;
        nst.direct_peers  = raw.direct_peers;
        nst.relayed_peers = raw.relayed_peers;
    }
    {
        std::lock_guard<std::mutex> nlk(g_soc.net_mu);
        g_soc.cached_net = nst;
    }

    const bool psnr_conn = (np_psnr_connected() != 0);
    g_soc.hud_psnr_connected.store(psnr_conn, std::memory_order_release);
    const char* oid_ptr = np_psnr_online_id();
    const std::string oid_str = (oid_ptr && *oid_ptr) ? std::string(oid_ptr) : std::string();

    NpMatching2RoomSnapshot rs{};
    const bool in_room = (np_matching2_get_room_snapshot(&rs) != 0);

    const bool is_rpcn_conn = (np_psnr_is_rpcn() != 0) && psnr_conn;
    rpcn_friend_entry rf[RPCN_MAX_FRIENDS];
    int nrf = 0;
    char reqs[RPCN_MAX_FRIENDS][17];
    int nreq = 0;
    if (is_rpcn_conn) {
        nrf = np_rpcn_get_friends(rf, RPCN_MAX_FRIENDS);
        nreq = np_rpcn_get_friend_requests(reqs, RPCN_MAX_FRIENDS);
    }

    std::vector<std::string> query_names;
    bool should_query = false;
    const uint64_t now = now_ms();
    const bool overlay_open = g_soc.overlay_open.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> lk(g_soc.mu);
        if (!oid_str.empty()) {
            g_soc.self_id = oid_str;
        }
        g_soc.room = {};
        bool need_save = false;
        if (in_room) {
            g_soc.room.in_room = true;
            g_soc.room.room_id = rs.room_id;
            g_soc.room.me_member_id = rs.me_member_id;
            g_soc.room.owner_member_id = rs.owner_member_id;
            g_soc.room.max_members = rs.max_members;
            g_soc.room.flags = rs.flags;
            for (int i = 0; i < rs.member_count; i++) {
                std::string nm(rs.member_names[i]);
                if (nm.empty()) continue;
                g_soc.room.members.push_back(nm);
                if (to_lower_ascii(nm) != to_lower_ascii(g_soc.self_id) &&
                    !contains_ci(g_soc.recent, nm)) {
                    record_recent_locked(nm);
                    need_save = true;
                }
            }
        }

        if (is_rpcn_conn) {
            for (int i = 0; i < nrf; i++) {
                std::string fn(rf[i].npid);
                if (fn.empty() || !validate_online_id(fn)) continue;
                if (!contains_ci(g_soc.friends, fn) && g_soc.friends.size() < kMaxFriends) {
                    g_soc.friends.push_back(fn);
                    need_save = true;
                }
                PilotPresenceInfo pi;
                pi.online_id = fn;
                pi.status = rf[i].online ? PilotPresenceStatus::Online : PilotPresenceStatus::Offline;
                g_soc.presence_by_lower[to_lower_ascii(fn)] = std::move(pi);
            }

            g_soc.friend_requests.clear();
            for (int i = 0; i < nreq; i++) {
                reqs[i][16] = '\0';
                std::string rn(reqs[i]);
                if (rn.empty() || !validate_online_id(rn)) continue;
                if (!g_soc.self_id.empty() && to_lower_ascii(rn) == to_lower_ascii(g_soc.self_id)) continue;
                if (contains_ci(g_soc.blocked, rn)) continue;
                if (!contains_ci(g_soc.friend_requests, rn)) {
                    g_soc.friend_requests.push_back(rn);
                }
                if (!contains_ci(g_soc.toasted_friend_requests, rn)) {
                    g_soc.toasted_friend_requests.push_back(rn);
                    if (g_soc.unread_friend_requests < g_soc.friend_requests.size()) {
                        g_soc.unread_friend_requests++;
                    }
                    enqueue_toast_locked(SocialToastKind::FriendRequest,
                                         "FRIEND REQUEST FROM " + rn,
                                         "Accept in Online & Friends",
                                         now);
                }
            }
        } else {
            g_soc.friend_requests.clear();
        }
        if (need_save) save_locked();
        publish_hud_atomics_locked();

        const uint64_t interval_ms = overlay_open ? 4000ull : 15000ull;
        if (psnr_conn &&
            (g_soc.presence_dirty || now - g_soc.last_presence_query_ms >= interval_ms)) {
            for (const auto& f : g_soc.friends) {
                if (query_names.size() < 64) query_names.push_back(f);
            }
            for (const auto& r : g_soc.recent) {
                if (query_names.size() < 64 && !contains_ci(query_names, r)) {
                    query_names.push_back(r);
                }
            }
            if (!query_names.empty()) {
                should_query = true;
                g_soc.last_presence_query_ms = now;
                g_soc.presence_dirty = false;
            }
        }
    }

    if (should_query) {
        std::vector<uint8_t> body(1 + query_names.size() * 16, 0);
        body[0] = static_cast<uint8_t>(query_names.size());
        for (size_t i = 0; i < query_names.size(); i++) {
            const size_t n = std::min<size_t>(16, query_names[i].size());
            std::memcpy(body.data() + 1 + i * 16, query_names[i].data(), n);
        }
        np_psnr_request(PSNR_QUERY_PRESENCE, body.data(), static_cast<uint32_t>(body.size()),
                        on_presence_reply, nullptr);
    }
}

struct SocialWorkerGuard {
    ~SocialWorkerGuard()
    {
        {
            std::lock_guard<std::mutex> lk(g_soc.worker_mu);
            g_soc.worker_stop = true;
        }
        g_soc.worker_cv.notify_all();
        if (g_soc.worker_thread.joinable()) {
            g_soc.worker_thread.join();
        }
    }
};
SocialWorkerGuard g_social_worker_guard;

void ensure_social_worker_started()
{
    static std::atomic<bool> s_started_fast{false};
    if (s_started_fast.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(g_soc.worker_mu);
    if (g_soc.worker_started || g_soc.worker_stop) {
        s_started_fast.store(true, std::memory_order_release);
        return;
    }
    g_soc.worker_started = true;
    g_soc.worker_thread = std::thread([]() {
        for (;;) {
            social_poll_once_bg();
            std::unique_lock<std::mutex> wlk(g_soc.worker_mu);
            if (g_soc.worker_stop) break;
            g_soc.worker_cv.wait_for(wlk, std::chrono::milliseconds(250),
                                     []() { return g_soc.worker_stop; });
            if (g_soc.worker_stop) break;
        }
    });
    s_started_fast.store(true, std::memory_order_release);
}
#endif

void social_tick(bool overlay_open)
{
#ifndef ACV_SOCIAL_UNIT_TEST
    const bool prev = g_soc.overlay_open.exchange(overlay_open, std::memory_order_acq_rel);
    ensure_social_worker_started();
    if (overlay_open && !prev) {
        g_soc.worker_cv.notify_one();
    }
#else
    (void)overlay_open;
#endif
}

std::vector<uint8_t> social_build_invite_wire(const std::string& target_online_id, uint64_t room_id,
                                              const uint8_t* payload, size_t payload_len)
{
    const bool use_custom = (payload != nullptr && payload_len > 0);
    const size_t plen = use_custom ? std::min<size_t>(payload_len, 256u) : 8u;
    std::vector<uint8_t> body(16u + 8u + 2u + plen, 0);
    std::memcpy(body.data(), target_online_id.data(), std::min<size_t>(16u, target_online_id.size()));
    write_be64(body.data() + 16, room_id);
    write_be16(body.data() + 24, static_cast<uint16_t>(plen));
    if (use_custom) {
        std::memcpy(body.data() + 26, payload, plen);
    } else {
        write_be64(body.data() + 26, room_id);
    }
    return body;
}

bool social_send_invite(const std::string& target_online_id, uint64_t room_id, std::string* err)
{
    std::string target = trim_ascii(target_online_id);
    if (!validate_online_id(target, err)) return false;

    uint64_t rid = room_id;
    std::vector<uint8_t> payload;
    {
        std::lock_guard<std::mutex> lk(g_soc.mu);
        if (rid == 0) rid = g_soc.room.room_id;
        if (!g_soc.self_id.empty() && to_lower_ascii(target) == to_lower_ascii(g_soc.self_id)) {
            if (err) *err = "Cannot invite yourself";
            return false;
        }
        if (g_soc.active_gui_kind == PendingNpGuiKind::Invite && !g_soc.pending_invite_payload.empty()) {
            payload = g_soc.pending_invite_payload;
        }
    }
    if (rid == 0) {
        if (err) *err = "Create or join a Free Battle room first";
        return false;
    }

#ifndef ACV_SOCIAL_UNIT_TEST
    if (!np_psnr_connected()) {
        if (err) *err = "Not connected to matchmaking server";
        return false;
    }
    // Wire: target_name:fixed[16] | room_id:u64 | payload_len:u16 | payload[payload_len]
    // Preserves ACV's raw sceNpBasicSendMessageGui attachment bytes when invited via ACV's Invite button.
    const std::vector<uint8_t> body = social_build_invite_wire(
        target, rid, payload.empty() ? nullptr : payload.data(), payload.size());

    auto* user_copy = new std::string(target);
    uint32_t req = np_psnr_request(PSNR_SEND_INVITE, body.data(), static_cast<uint32_t>(body.size()),
                                   on_send_invite_reply, user_copy);
    if (req == 0) {
        delete user_copy;
        if (err) *err = "Failed sending invite (offline)";
        return false;
    }
#endif
    return true;
}

bool social_join_invite(size_t index, std::string* err)
{
    SocialInvite inv;
    {
        std::lock_guard<std::mutex> lk(g_soc.mu);
        if (index >= g_soc.invites.size()) {
            if (err) *err = "Invite is no longer available";
            return false;
        }
        inv = g_soc.invites[index];
        if (g_soc.room.in_room && g_soc.room.room_id == inv.room_id && inv.room_id != 0) {
            std::string msg = "Already in Room #" + std::to_string(inv.room_id);
            g_soc.last_feedback = msg;
            g_soc.last_feedback_err = false;
            if (err) *err = msg;
            return false;
        }
    }

#ifndef ACV_SOCIAL_UNIT_TEST
    if (!np_psnr_connected()) {
        std::string msg = "Not connected to matchmaking server";
        {
            std::lock_guard<std::mutex> lk(g_soc.mu);
            g_soc.last_feedback = msg;
            g_soc.last_feedback_err = true;
        }
        if (err) *err = msg;
        return false;
    }
    if (!np_basic_has_context_handler()) {
        std::string msg = "Enter Online / Free Battle menu first, then click JOIN";
        {
            std::lock_guard<std::mutex> lk(g_soc.mu);
            g_soc.last_feedback = msg;
            g_soc.last_feedback_err = true;
        }
        if (err) *err = msg;
        return false;
    }
    const s32 rc = np_basic_trigger_invite_join(
        inv.from_name.c_str(),
        inv.room_id,
        inv.payload.empty() ? nullptr : inv.payload.data(),
        static_cast<u32>(inv.payload.size()));
    if (rc != 0) {
        std::string msg = "Unable to start invite join right now";
        {
            std::lock_guard<std::mutex> lk(g_soc.mu);
            g_soc.last_feedback = msg;
            g_soc.last_feedback_err = true;
        }
        if (err) *err = msg;
        return false;
    }
#endif

    {
        std::lock_guard<std::mutex> lk(g_soc.mu);
        if (index < g_soc.invites.size() &&
            g_soc.invites[index].room_id == inv.room_id &&
            to_lower_ascii(g_soc.invites[index].from_name) == to_lower_ascii(inv.from_name)) {
            g_soc.invites.erase(g_soc.invites.begin() + static_cast<ptrdiff_t>(index));
        }
        g_soc.unread_invites = 0;
        publish_hud_atomics_locked();
        g_soc.last_feedback = "Joining " + inv.from_name + "'s Room #" + std::to_string(inv.room_id) + "...";
        g_soc.last_feedback_err = false;
    }
    return true;
}

void social_dismiss_invite(size_t index)
{
    std::lock_guard<std::mutex> lk(g_soc.mu);
    if (index < g_soc.invites.size()) {
        g_soc.invites.erase(g_soc.invites.begin() + static_cast<ptrdiff_t>(index));
        if (g_soc.unread_invites > g_soc.invites.size()) g_soc.unread_invites = g_soc.invites.size();
        publish_hud_atomics_locked();
    }
}

PendingNpGuiEvent social_take_pending_gui_open()
{
    if (!g_soc.has_pending_gui.load(std::memory_order_acquire)) {
        return {};
    }
    std::lock_guard<std::mutex> lk(g_soc.mu);
    PendingNpGuiEvent ev = g_soc.pending_gui;
    g_soc.pending_gui = {};
    g_soc.has_pending_gui.store(false, std::memory_order_release);
    return ev;
}

bool social_has_active_gui()
{
    std::lock_guard<std::mutex> lk(g_soc.mu);
    return g_soc.active_gui_kind != PendingNpGuiKind::None;
}

void social_finish_active_gui(bool invite_sent)
{
    PendingNpGuiKind kind = PendingNpGuiKind::None;
    {
        std::lock_guard<std::mutex> lk(g_soc.mu);
        kind = g_soc.active_gui_kind;
        g_soc.active_gui_kind = PendingNpGuiKind::None;
        g_soc.pending_invite_payload.clear();
    }
#ifndef ACV_SOCIAL_UNIT_TEST
    if (kind == PendingNpGuiKind::Profile) {
        np_gui_finish_profile(0);
    } else if (kind == PendingNpGuiKind::Invite) {
        np_gui_finish_invite(invite_sent ? 0 : static_cast<s32>(0x8002A670u));
    }
#else
    (void)kind; (void)invite_sent;
#endif
}

PilotPresenceInfo social_lookup_pilot(const std::string& online_id)
{
    std::lock_guard<std::mutex> lk(g_soc.mu);
    PilotPresenceInfo out;
    out.online_id = online_id;
    auto it = g_soc.presence_by_lower.find(to_lower_ascii(online_id));
    if (it != g_soc.presence_by_lower.end()) {
        out = it->second;
        if (out.online_id.empty()) out.online_id = online_id;
    }
    return out;
}

bool social_has_hud_alert()
{
    if (g_soc.hud_unread_total.load(std::memory_order_acquire) > 0u) return true;
    const uint64_t until = g_soc.hud_toast_until_ms.load(std::memory_order_acquire);
    return until != 0ull && now_ms() < until;
}

SocialNetStatus social_get_net_status()
{
    std::lock_guard<std::mutex> lk(g_soc.net_mu);
    return g_soc.cached_net;
}

SocialSnapshot social_get_snapshot()
{
    SocialSnapshot snap;
    const uint64_t now = now_ms();
    std::lock_guard<std::mutex> lk(g_soc.mu);
#ifndef ACV_SOCIAL_UNIT_TEST
    snap.psnr_connected = g_soc.hud_psnr_connected.load(std::memory_order_acquire);
#endif
    snap.self_online_id = g_soc.self_id;
    snap.room = g_soc.room;
    snap.friend_requests = g_soc.friend_requests;
    snap.blocked = g_soc.blocked;
    snap.invites = g_soc.invites;
    snap.last_feedback = g_soc.last_feedback;
    snap.last_feedback_err = g_soc.last_feedback_err;

    for (const auto& f : g_soc.friends) {
        PilotPresenceInfo p;
        p.online_id = f;
        auto it = g_soc.presence_by_lower.find(to_lower_ascii(f));
        if (it != g_soc.presence_by_lower.end()) {
            p = it->second;
            p.online_id = f;
        }
        snap.friends.push_back(std::move(p));
    }
    // Sort friends: InRoom/InMatch/Online first, then alphabetical.
    std::stable_sort(snap.friends.begin(), snap.friends.end(),
                     [](const PilotPresenceInfo& a, const PilotPresenceInfo& b) {
                         int ra = (a.status != PilotPresenceStatus::Offline) ? 0 : 1;
                         int rb = (b.status != PilotPresenceStatus::Offline) ? 0 : 1;
                         if (ra != rb) return ra < rb;
                         return to_lower_ascii(a.online_id) < to_lower_ascii(b.online_id);
                     });

    for (const auto& r : g_soc.recent) {
        PilotPresenceInfo p;
        p.online_id = r;
        auto it = g_soc.presence_by_lower.find(to_lower_ascii(r));
        if (it != g_soc.presence_by_lower.end()) {
            p = it->second;
            p.online_id = r;
        }
        snap.recent.push_back(std::move(p));
    }

    advance_toast_locked(now);
    snap.unread_invites = std::min(g_soc.unread_invites, g_soc.invites.size());
    snap.unread_friend_requests = std::min(g_soc.unread_friend_requests, g_soc.friend_requests.size());
    if (now < g_soc.toast_until_ms && !g_soc.toast_title.empty()) {
        snap.toast.active = true;
        snap.toast.kind = g_soc.toast_kind;
        snap.toast.title = g_soc.toast_title;
        snap.toast.detail = g_soc.toast_detail;
        snap.toast.remaining_sec = static_cast<float>(g_soc.toast_until_ms - now) / 1000.0f;
        snap.toast.queued_more = g_soc.toast_queue.size();
    }
    return snap;
}

std::string social_format_room_share_text(const SocialRoomSnapshot& room, const std::string& self_id,
                                          const std::string& server_host, int server_port)
{
    const char* env_t = std::getenv("OVERED_TITLE");
    const bool is_acvd = env_t && (to_lower_ascii(env_t) == "acvd" || to_lower_ascii(env_t) == "vd" ||
                                   to_lower_ascii(env_t) == "blus31194");
    const std::string host = server_host.empty() ? (is_acvd ? "vd.overed.link" : "v.overed.link") : server_host;
    const int port = server_port > 0 ? server_port : 36100;
    std::ostringstream oss;
    oss << (is_acvd ? "OveredV (ACVD) Online" : "OveredV (ACV) Free Battle")
        << " | Server: " << host << ":" << port;
    if (room.in_room) {
        oss << " | Room #" << room.room_id << " (" << room.members.size() << "/"
            << static_cast<unsigned>(room.max_members) << ")";
    }
    if (!self_id.empty()) {
        oss << " | Pilot: " << self_id;
    }
    oss << " | https://overed.link/";
    return oss.str();
}

bool social_parse_presence_reply(const uint8_t* data, size_t len, std::vector<PilotPresenceInfo>& out)
{
    out.clear();
    if (!data || len < 1) return false;
    const size_t count = data[0];
    if (count > 64 || len != 1 + count * 27) return false;
    out.reserve(count);
    for (size_t i = 0; i < count; i++) {
        const uint8_t* e = data + 1 + i * 27;
        PilotPresenceInfo info;
        info.online_id = read_fixed16(e);
        uint8_t st = e[16];
        info.status = (st <= 3) ? static_cast<PilotPresenceStatus>(st) : PilotPresenceStatus::Offline;
        info.room_id = read_be64(e + 17);
        info.cur_players = e[25];
        info.max_players = e[26];
        out.push_back(std::move(info));
    }
    return true;
}

bool social_parse_invite_push(const uint8_t* data, size_t len, SocialInvite& out)
{
    out = {};
    if (!data || len < 32) return false;
    out.from_user = read_be32(data);
    out.from_name = read_fixed16(data + 4);
    out.room_id = read_be64(data + 20);
    out.cur_players = data[28];
    out.max_players = data[29];
    uint16_t plen = static_cast<uint16_t>((static_cast<uint16_t>(data[30]) << 8) | data[31]);
    if (32u + plen != len || out.from_name.empty()) return false;
    if (plen > 0) {
        out.payload.assign(data + 32, data + 32 + plen);
    }
    return true;
}

} // namespace acv
