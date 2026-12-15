#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace acv {

enum class PilotPresenceStatus : uint8_t {
    Offline = 0,
    Online  = 1,
    InRoom  = 2,
    InMatch = 3,
};

struct PilotPresenceInfo {
    std::string         online_id;
    PilotPresenceStatus status = PilotPresenceStatus::Offline;
    uint64_t            room_id = 0;
    uint8_t             cur_players = 0;
    uint8_t             max_players = 0;
};

struct SocialInvite {
    uint32_t             from_user = 0;
    std::string          from_name;
    uint64_t             room_id = 0;
    uint8_t              cur_players = 0;
    uint8_t              max_players = 0;
    uint64_t             received_ms = 0;
    std::vector<uint8_t> payload;
};

struct SocialRoomSnapshot {
    bool                     in_room = false;
    uint64_t                 room_id = 0;
    uint16_t                 me_member_id = 0;
    uint16_t                 owner_member_id = 0;
    uint8_t                  max_members = 0;
    uint32_t                 flags = 0;
    std::vector<std::string> members;
};

enum class PendingNpGuiKind : uint8_t {
    None    = 0,
    Profile = 1,
    Invite  = 2,
};

struct PendingNpGuiEvent {
    PendingNpGuiKind kind = PendingNpGuiKind::None;
    std::string      target_online_id;
    uint64_t         room_id = 0;
};

enum class SocialToastKind : uint8_t {
    None          = 0,
    RoomInvite    = 1,
    FriendRequest = 2,
};

struct SocialToast {
    bool            active = false;
    SocialToastKind kind = SocialToastKind::None;
    std::string     title;
    std::string     detail;
    float           remaining_sec = 0.0f;
    size_t          queued_more = 0;
};

struct SocialNetStatus {
    bool enabled      = false;
    bool connected    = false;
    bool reconnecting = false;
    bool link_suspect = false;
    int  rtt_ms       = -1;
    int  reply_age_ms = 0;
    int  direct_peers = 0;
    int  relayed_peers = 0;
};

struct SocialSnapshot {
    bool                           psnr_connected = false;
    std::string                    self_online_id;
    SocialRoomSnapshot             room;
    std::vector<PilotPresenceInfo> friends;
    std::vector<std::string>       friend_requests;
    std::vector<PilotPresenceInfo> recent;
    std::vector<std::string>       blocked;
    std::vector<SocialInvite>      invites;
    SocialToast                    toast;
    size_t                         unread_invites = 0;
    size_t                         unread_friend_requests = 0;
    std::string                    last_feedback;
    bool                           last_feedback_err = false;
};

/* Lifecycle */
void social_init(const std::string& gamedata_dir, const std::string& self_online_id);
void social_enable_gui_hooks(void (*wake_overlay_cb)(void) = nullptr);
void social_set_self_online_id(const std::string& self_online_id);

/* Friends / block / recent management (persists atomically to gamedata/social.ini) */
bool social_add_friend(const std::string& online_id, std::string* err = nullptr);
bool social_accept_friend_request(const std::string& online_id, std::string* err = nullptr);
bool social_decline_friend_request(const std::string& online_id);
bool social_remove_friend(const std::string& online_id);
bool social_is_friend(const std::string& online_id);

bool social_block_pilot(const std::string& online_id, std::string* err = nullptr);
bool social_unblock_pilot(const std::string& online_id);
bool social_is_blocked(const std::string& online_id);

void social_record_recent(const std::string& online_id);

/* Presence, invites & Mini-XMB bridge */
void social_tick(bool overlay_open);
void social_request_presence_now();
void social_mark_notifications_read();
bool social_send_invite(const std::string& target_online_id, uint64_t room_id, std::string* err = nullptr);
bool social_join_invite(size_t index, std::string* err = nullptr);
void social_dismiss_invite(size_t index);
bool social_receive_invite_wire(const uint8_t* data, size_t len);

/* Mini-XMB open/close coordination with acv_menu.cpp */
PendingNpGuiEvent social_take_pending_gui_open();
void              social_finish_active_gui(bool invite_sent);
bool              social_has_active_gui();

/* Thread-safe UI snapshot & lock-free/non-blocking HUD helpers (safe for RSX Submit thread) */
SocialSnapshot    social_get_snapshot();
bool              social_has_hud_alert();
SocialNetStatus   social_get_net_status();
PilotPresenceInfo social_lookup_pilot(const std::string& online_id);
std::string       social_format_room_share_text(const SocialRoomSnapshot& room, const std::string& self_id,
                                                const std::string& server_host, int server_port);

/* Pure wire builders & parsers (exposed for unit tests) */
std::vector<uint8_t> social_build_invite_wire(const std::string& target_online_id, uint64_t room_id,
                                              const uint8_t* payload, size_t payload_len);
bool social_parse_presence_reply(const uint8_t* data, size_t len, std::vector<PilotPresenceInfo>& out);
bool social_parse_invite_push(const uint8_t* data, size_t len, SocialInvite& out);

} // namespace acv
