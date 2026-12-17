/*
 * Standalone unit tests for Patch 0047 online/leaderboard/voice HLE fixes
 * and all Codex audit regression checks:
 *   - sceNpScore: exact PS3 SDK SceNpScoreRankData (128 B) / PlayerRankData (136 B) /
 *     NpIdPcId (44 B) ABI layout assertions, undersized-buffer/canary/wrap guards,
 *     GAME_RANKING_NOT_FOUND (0x8002A412) on empty replies, BAD_RESPONSE (0x8002A10B)
 *     on truncated replies, timestamp overflow clamp, nonzero pcId explicit rejection,
 *     4-arg CensorCommentAsync & 3-arg CensorComment validation + busy preservation
 *   - sceNpMatching2: official 0x800223xx error codes, 1-arg GetMemoryInfo,
 *     ClearEventData freeing ring slot, post-termination NOT_INITIALIZED, GrantRoomOwner
 *   - sceNp: ManagerGetAvatarUrl zeroing 128-byte guest buffer, sceNpDrmIsAvailable
 *   - cellVoice: official 0x803108xx error codes, LV2 key validation, FIFO repeated
 *     key+source registration/removal, and concurrent Init/End/Queue thread safety
 */
#include "ps3emu/ps3types.h"
#include "ps3emu/error_codes.h"
#include "ps3emu/nid.h"
#include "../../ps3recomp/runtime/ppu/ppu_context.h"
#include "../../ps3recomp/runtime/ppu/ppu_memory.h"
#include "../../ps3recomp/libs/network/sceNp.h"
#include "../../ps3recomp/libs/network/sceNpMatching2.h"
#include "../../ps3recomp/libs/network/np_psnr.h"
#include "../../ps3recomp/libs/audio/cellVoice.h"

#include <assert.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---- Independent PS3 SDK ABI layout verification ---- */
typedef struct {
    SceNpId npId;            /* 0x00 (36 B) */
    char    onlineName[52];  /* 0x24 (48 data + term + 3 pad) */
    s32     pcId;            /* 0x58 */
    u32     serialRank;      /* 0x5C */
    u32     rank;            /* 0x60 */
    u32     highestRank;     /* 0x64 */
    s32     hasGameData;     /* 0x68 */
    u8      pad[4];          /* 0x6C */
    s64     scoreValue;      /* 0x70 */
    u64     recordDate;      /* 0x78 */
} SdkScoreRankData;

typedef struct {
    s32              hasData;
    u8               pad[4];
    SdkScoreRankData rankData;
} SdkScorePlayerRankData;

typedef struct {
    SceNpId npId;
    s32     pcId;
    u8      pad[4];
} SdkScoreNpIdPcId;

_Static_assert(sizeof(SdkScoreRankData) == 128, "SceNpScoreRankData must be 128 bytes");
_Static_assert(offsetof(SdkScoreRankData, pcId) == 0x58, "pcId offset");
_Static_assert(offsetof(SdkScoreRankData, serialRank) == 0x5C, "serialRank offset");
_Static_assert(offsetof(SdkScoreRankData, rank) == 0x60, "rank offset");
_Static_assert(offsetof(SdkScoreRankData, highestRank) == 0x64, "highestRank offset");
_Static_assert(offsetof(SdkScoreRankData, hasGameData) == 0x68, "hasGameData offset");
_Static_assert(offsetof(SdkScoreRankData, scoreValue) == 0x70, "scoreValue offset");
_Static_assert(offsetof(SdkScoreRankData, recordDate) == 0x78, "recordDate offset");
_Static_assert(sizeof(SdkScorePlayerRankData) == 136, "SceNpScorePlayerRankData must be 136 bytes");
_Static_assert(offsetof(SdkScorePlayerRankData, rankData) == 8, "rankData offset");
_Static_assert(sizeof(SdkScoreNpIdPcId) == 44, "SceNpScoreNpIdPcId must be 44 bytes");
_Static_assert(offsetof(SdkScoreNpIdPcId, pcId) == 36, "NpIdPcId.pcId offset");

/* ---- Runtime / memory stubs ---- */
uint8_t* vm_base = NULL;
int g_resv_store_active = 0;
uint32_t g_ww_lo = 0, g_ww_hi = 0;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
int  spu_coh_is_reserved(uint32_t addr) { (void)addr; return 0; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}
void spu_lockline_lock_ea(uint32_t ea, uint32_t len) { (void)ea; (void)len; }
void spu_lockline_unlock_ea(uint32_t ea, uint32_t len) { (void)ea; (void)len; }
void spu_coh_notify_write(uint32_t addr) { (void)addr; }
void ps3_ww_report_inline(uint32_t addr, uint64_t val, int width) { (void)addr; (void)val; (void)width; }
int  ps3_log_verbose(void) { return 0; }
uint64_t ppu_guest_call(uint32_t opd, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{ (void)opd; (void)a0; (void)a1; (void)a2; (void)a3; return 0; }

/* ---- LV2 event queue mock (thread-safe) ---- */
static pthread_mutex_t s_evq_mu = PTHREAD_MUTEX_INITIALIZER;
static uint32_t s_evq_next_id = 10;
static uint64_t s_evq_keys[512];
static uint32_t s_evq_ids[512];
static int      s_evq_n = 0;

uint32_t sys_event_queue_create_direct(uint64_t key, int32_t size)
{
    (void)size;
    pthread_mutex_lock(&s_evq_mu);
    uint32_t qid = s_evq_next_id++;
    if (s_evq_n < 512) {
        s_evq_keys[s_evq_n] = key;
        s_evq_ids[s_evq_n] = qid;
        s_evq_n++;
    }
    pthread_mutex_unlock(&s_evq_mu);
    return qid;
}

uint32_t sys_event_find_queue_by_key(uint64_t key)
{
    uint32_t out = 0;
    pthread_mutex_lock(&s_evq_mu);
    for (int i = 0; i < s_evq_n; i++) {
        if (s_evq_keys[i] == key) { out = s_evq_ids[i]; break; }
    }
    pthread_mutex_unlock(&s_evq_mu);
    return out;
}

/* ---- HLE ctx handler registry capture ---- */
typedef void (*ctx_fn_t)(ppu_context*);
static struct { uint32_t nid; const char* name; ctx_fn_t fn; } s_ctx_reg[16];
static int s_ctx_reg_n = 0;
void ps3_hle_register_ctx(uint32_t nid, const char* name, ctx_fn_t fn)
{
    assert(s_ctx_reg_n < 16);
    s_ctx_reg[s_ctx_reg_n].nid = nid;
    s_ctx_reg[s_ctx_reg_n].name = name;
    s_ctx_reg[s_ctx_reg_n].fn = fn;
    s_ctx_reg_n++;
}
static ctx_fn_t find_ctx_fn(const char* name)
{
    uint32_t nid = ps3_compute_nid(name);
    for (int i = 0; i < s_ctx_reg_n; i++) {
        if (s_ctx_reg[i].nid == nid) return s_ctx_reg[i].fn;
    }
    return NULL;
}

/* ---- psnr mock capture ---- */
static uint8_t s_req_type = 0;
static uint8_t s_req_body[4096];
static uint32_t s_req_len = 0;
static np_psnr_reply_fn s_reply_fn = NULL;
static void* s_reply_user = NULL;

static int s_mock_signed_in = 1;
static int s_mock_rpcn_ticket_mode = 0; /* 0 = non-RPCN (local), 1 = signed RPCN ticket, -1 = RPCN fail */
static uint8_t s_mock_rpcn_ticket[64];
static uint32_t s_mock_rpcn_ticket_len = 0;
int np_psnr_enabled(void) { return 1; }
int np_psnr_is_rpcn(void) { return s_mock_rpcn_ticket_mode != 0; }
int np_psnr_request_ticket(const char* service_id, const uint8_t* cookie, uint32_t cookie_len,
                           uint8_t* out_buf, uint32_t out_cap, uint32_t* out_len)
{
    (void)service_id; (void)cookie; (void)cookie_len;
    if (s_mock_rpcn_ticket_mode == 0) return 0;
    if (s_mock_rpcn_ticket_mode < 0) return -1;
    if (!out_buf || !out_len || s_mock_rpcn_ticket_len > out_cap) return -1;
    memcpy(out_buf, s_mock_rpcn_ticket, s_mock_rpcn_ticket_len);
    *out_len = s_mock_rpcn_ticket_len;
    return 1;
}
int np_psnr_signed_in(void) { return s_mock_signed_in; }
int np_psnr_connect(const char* comm_id) { (void)comm_id; return 0; }
int np_psnr_connected(void) { return 1; }
const char* np_psnr_online_id(void) { return "TestRaven"; }
static int s_mock_peer_connected = 0;
static uint32_t s_mock_world_id = 65537u;
static int (*s_mock_sig_pending_fn)(const uint8_t ip[4], uint16_t port) = NULL;
static void (*s_mock_push_fn)(const psnr_msg*) = NULL;
static void (*s_mock_tick_fn)(void) = NULL;
int np_psnr_peer_endpoint(uint16_t member_id, uint8_t ip[4], uint16_t* port)
{ (void)member_id; (void)ip; (void)port; return 0; }
int np_psnr_peer_endpoint_in_room(uint64_t room_id, uint16_t member_id, uint8_t ip[4], uint16_t* port)
{ (void)room_id; return np_psnr_peer_endpoint(member_id, ip, port); }
int np_psnr_freeze_peer_endpoint(uint64_t room_id, uint16_t member_id, uint8_t ip[4], uint16_t* port)
{ (void)room_id; return np_psnr_peer_endpoint(member_id, ip, port); }
int np_psnr_peer_connected(uint16_t member_id)
{ (void)member_id; return s_mock_peer_connected; }
int np_psnr_peer_connected_in_room(uint64_t room_id, uint16_t member_id)
{ (void)room_id; return np_psnr_peer_connected(member_id); }
static uint32_t s_worlds[2] = { 65537u, 65538u };
int np_psnr_world_list(uint32_t* out, int max_count)
{
    int n = max_count < 2 ? max_count : 2;
    for (int i = 0; i < n; i++) out[i] = s_worlds[i];
    return n;
}
uint32_t np_psnr_world_id(void) { return s_mock_world_id; }
void np_psnr_set_world_id(uint32_t world_id) { if (world_id) s_mock_world_id = world_id; }
static np_room_opts s_mock_room_opts;
static int s_mock_has_room_opts = 0;
static np_search_opts s_mock_search_opts;
static int s_mock_has_search_opts = 0;
static np_room_meta s_mock_room_meta;
static int s_mock_has_room_meta = 0;
static int s_mock_has_member_meta = 0;
static uint8_t s_mock_member_team_id = 0;
static uint8_t s_mock_member_group_id = 0;
static uint32_t s_mock_member_flag_attr = 0;
void np_psnr_set_room_password(const uint8_t pwd[8], int has_pwd, uint64_t slot_mask)
{
    (void)pwd; (void)has_pwd; (void)slot_mask;
}
void np_psnr_set_room_opts(const np_room_opts* opts)
{
    if (opts) { s_mock_room_opts = *opts; s_mock_has_room_opts = 1; }
    else { memset(&s_mock_room_opts, 0, sizeof(s_mock_room_opts)); s_mock_has_room_opts = 0; }
}
void np_psnr_set_search_opts(const np_search_opts* opts)
{
    if (opts) { s_mock_search_opts = *opts; s_mock_has_search_opts = 1; }
    else { memset(&s_mock_search_opts, 0, sizeof(s_mock_search_opts)); s_mock_has_search_opts = 0; }
}
int np_psnr_get_room_meta(uint64_t room_id, np_room_meta* out)
{
    (void)room_id;
    if (!s_mock_has_room_meta || !out) return 0;
    *out = s_mock_room_meta;
    return 1;
}
int np_psnr_get_member_meta(uint64_t room_id, uint16_t member_id,
                            uint8_t* out_team_id, uint8_t* out_group_id, uint32_t* out_flag_attr)
{
    (void)room_id; (void)member_id;
    if (!s_mock_has_member_meta) return 0;
    if (out_team_id) *out_team_id = s_mock_member_team_id;
    if (out_group_id) *out_group_id = s_mock_member_group_id;
    if (out_flag_attr) *out_flag_attr = s_mock_member_flag_attr;
    return 1;
}
void np_psnr_pump(void) { if (s_mock_tick_fn) s_mock_tick_fn(); }
void np_psnr_on_push(void (*fn)(const psnr_msg*)) { s_mock_push_fn = fn; }
void np_psnr_on_tick(void (*fn)(void)) { s_mock_tick_fn = fn; }
void np_psnr_on_sig_pending(int (*fn)(const uint8_t ip[4], uint16_t port)) { s_mock_sig_pending_fn = fn; }
void np_psnr_punch(uint32_t user, const uint8_t ip[4], uint16_t port) { (void)user; (void)ip; (void)port; }
void np_psnr_peer_left(uint32_t user) { (void)user; }
uint32_t np_psnr_request(uint8_t type, const void* body, uint32_t len, np_psnr_reply_fn fn, void* user)
{
    s_req_type = type;
    s_req_len = len < sizeof(s_req_body) ? len : (uint32_t)sizeof(s_req_body);
    if (body && s_req_len) memcpy(s_req_body, body, s_req_len);
    s_reply_fn = fn;
    s_reply_user = user;
    return 1;
}

static void deliver_reply(uint8_t type, const uint8_t* data, uint32_t len)
{
    psnr_msg m = { type, 1, (uint8_t*)data, len };
    assert(s_reply_fn != NULL);
    np_psnr_reply_fn fn = s_reply_fn;
    void* u = s_reply_user;
    s_reply_fn = NULL;
    fn(u, &m);
}

/* ---- cellSysutil callback capture ---- */
static uint32_t s_cb_opd = 0;
static uint64_t s_cb_args[8];
s32 cellSysutilQueueGuestCallbackArgs(u32 opd, const u64 args[8])
{
    s_cb_opd = opd;
    memcpy(s_cb_args, args, sizeof(s_cb_args));
    return CELL_OK;
}

/* Forward declarations for sceNpScore functions */
extern void np_score_register_ctx(void);
extern s32 sceNpScoreCreateTitleCtx(u32 commId, u32 passphrase, u32 selfNpId);
extern s32 sceNpScoreDestroyTitleCtx(s32 titleCtxId);
extern s32 sceNpScoreCreateTransactionCtx(s32 titleCtxId);
extern s32 sceNpScoreDestroyTransactionCtx(s32 transId);
extern s32 sceNpScorePollAsync(s32 transId, u32 result);
extern s32 sceNpScoreCensorComment(s32 transId, u32 comment, u32 option);
extern s32 sceNpScoreCensorCommentAsync(s32 transId, u32 comment, s32 prio, u32 option);

static uint8_t* append_rank_entry(uint8_t* p, uint32_t rank, const char* oid, int64_t score,
                                  const char* comment, uint64_t when)
{
    p = psnr_put32(p, rank);
    memset(p, 0, 16);
    size_t ol = strlen(oid);
    if (ol > 16) ol = 16;
    memcpy(p, oid, ol);
    p += 16;
    p = psnr_put64(p, (uint64_t)score);
    size_t cl = comment ? strlen(comment) : 0;
    p = psnr_put16(p, (uint16_t)cl);
    if (cl) { memcpy(p, comment, cl); p += cl; }
    p = psnr_put64(p, when);
    return p;
}

static void test_np_score(void)
{
    np_score_register_ctx();
    ctx_fn_t by_range_async = find_ctx_fn("sceNpScoreGetRankingByRangeAsync");
    ctx_fn_t by_npid_pcid_async = find_ctx_fn("sceNpScoreGetRankingByNpIdPcIdAsync");
    assert(by_range_async != NULL);
    assert(by_npid_pcid_async != NULL);
    assert(find_ctx_fn("sceNpScoreGetRankingByNpIdPcId") != NULL);

    u32 comm_ea = 0x1000;
    memcpy(vm_base + comm_ea, "NPWR03050", 9);
    s32 title = sceNpScoreCreateTitleCtx(comm_ea, 0, 0);
    assert(title > 0);
    s32 trans = sceNpScoreCreateTransactionCtx(title);
    assert(trans > 0);

    ppu_context ctx;
    u32 sp = 0x2000;
    u32 rank_ea = 0x10000;
    u32 comment_ea = 0x14000;
    u32 last_sort_ea = 0x18000;
    u32 total_ea = 0x18010;
    u32 res_ea = 0x18020;

    /* 1. Buffer bounds, canary, count > 100, and 32-bit wrap validation (Finding #1) */
    memset(vm_base + rank_ea, 0xA5, 3 * 128);
    memset(&ctx, 0, sizeof(ctx));
    ctx.gpr[1] = sp;
    ctx.gpr[3] = (u64)trans;
    ctx.gpr[4] = 1;
    ctx.gpr[5] = 1;
    ctx.gpr[6] = rank_ea;
    ctx.gpr[7] = 128; /* too small for arrayNum=2 (needs 256) */
    ctx.gpr[8] = comment_ea;
    ctx.gpr[9] = 2 * 64;
    vm_write64(sp + 112 + 8 * (10 - 9), 2);
    vm_write64(sp + 112 + 8 * (11 - 9), last_sort_ea);
    vm_write64(sp + 112 + 8 * (12 - 9), total_ea);
    by_range_async(&ctx);
    assert((u32)ctx.gpr[3] == 0x8002A1A7u); /* INSUFFICIENT_BUFFER */
    assert(vm_base[rank_ea] == 0xA5 && vm_base[rank_ea + 256] == 0xA5);

    /* Undersized commentArray */
    ctx.gpr[3] = (u64)trans;
    ctx.gpr[7] = 2 * 128;
    ctx.gpr[9] = 64; /* needs 128 */
    by_range_async(&ctx);
    assert((u32)ctx.gpr[3] == 0x8002A1A7u);

    /* 32-bit guest wrap boundary */
    ctx.gpr[3] = (u64)trans;
    ctx.gpr[6] = 0xFFFFFF80u; /* +256 wraps 32-bit guest EA */
    ctx.gpr[9] = 2 * 64;
    by_range_async(&ctx);
    assert((u32)ctx.gpr[3] == 0x8002A104u); /* INVALID_ARGUMENT */

    /* arrayNum > 100 rejected */
    ctx.gpr[3] = (u64)trans;
    ctx.gpr[6] = rank_ea;
    ctx.gpr[7] = 101 * 128;
    ctx.gpr[8] = 0;
    ctx.gpr[9] = 0;
    vm_write64(sp + 112 + 8 * (10 - 9), 101);
    by_range_async(&ctx);
    assert((u32)ctx.gpr[3] == 0x8002A1AEu); /* TOO_LARGE_RANGE */

    /* 2. Empty board returns GAME_RANKING_NOT_FOUND (0x8002A412) & leaves canary intact */
    memset(vm_base + rank_ea, 0xCC, 2 * 128);
    memset(vm_base + rank_ea + 2 * 128, 0x5A, 64); /* canary immediately past 2 entries */
    ctx.gpr[3] = (u64)trans;
    ctx.gpr[6] = rank_ea;
    ctx.gpr[7] = 2 * 128;
    ctx.gpr[8] = comment_ea;
    ctx.gpr[9] = 2 * 64;
    vm_write64(sp + 112 + 8 * (10 - 9), 2);
    by_range_async(&ctx);
    assert((s32)ctx.gpr[3] == 0);
    assert(s_req_type == PSNR_GET_RANKING);
    uint8_t empty_msg[6];
    psnr_put32(empty_msg, 0);
    psnr_put16(empty_msg + 4, 0);
    deliver_reply(PSNR_RANKING, empty_msg, sizeof(empty_msg));

    assert(sceNpScorePollAsync(trans, res_ea) == 0);
    assert(vm_read32(res_ea) == 0x8002A412u);
    assert(vm_read32(rank_ea) == 0);
    for (int i = 0; i < 64; i++) assert(vm_base[rank_ea + 2 * 128 + i] == 0x5A);

    /* 3. Truncated reply returns BAD_RESPONSE (0x8002A10B), NOT empty/partial (Finding #4) */
    memset(vm_base + rank_ea, 0xEE, 2 * 128);
    ctx.gpr[3] = (u64)trans;
    by_range_async(&ctx);
    assert((s32)ctx.gpr[3] == 0);
    uint8_t trunc_msg[20];
    psnr_put32(trunc_msg, 1);
    psnr_put16(trunc_msg + 4, 1); /* advertises 1 entry, only 14 bytes follow */
    memset(trunc_msg + 6, 0, 14);
    deliver_reply(PSNR_RANKING, trunc_msg, sizeof(trunc_msg));
    assert(sceNpScorePollAsync(trans, res_ea) == 0);
    assert(vm_read32(res_ea) == 0x8002A10Bu); /* BAD_RESPONSE */
    assert(vm_base[rank_ea] == 0xEE);        /* untouched */

    /* 4. Populated ByRange: exact SDK offsets & timestamp overflow clamp (Findings #2 & #4) */
    ctx.gpr[3] = (u64)trans;
    by_range_async(&ctx);
    assert((s32)ctx.gpr[3] == 0);
    uint8_t pop_msg[256];
    uint8_t* p = psnr_put32(pop_msg, 2);
    p = psnr_put16(p, 2);
    p = append_rank_entry(p, 1, "ChiefMerc", 98500, "Top", 1700000000ULL);
    p = append_rank_entry(p, 2, "TestRaven", 42000, "ACV", UINT64_MAX); /* overflow timestamp */
    deliver_reply(PSNR_RANKING, pop_msg, (uint32_t)(p - pop_msg));

    assert(sceNpScorePollAsync(trans, res_ea) == 0);
    assert(vm_read32(res_ea) == 2u);
    assert(vm_read32(total_ea) == 2u);
    assert(strcmp((const char*)(vm_base + rank_ea + 0x24), "ChiefMerc") == 0);
    assert(vm_read32(rank_ea + 0x58) == 0u);          /* pcId */
    assert(vm_read32(rank_ea + 0x5C) == 1u);          /* serialRank */
    assert(vm_read32(rank_ea + 0x60) == 1u);          /* rank */
    assert(vm_read32(rank_ea + 0x64) == 1u);          /* highestRank */
    assert(vm_read32(rank_ea + 0x68) == 0u);          /* hasGameData */
    assert(vm_read64(rank_ea + 0x70) == 98500ULL);    /* scoreValue */
    assert(vm_read64(rank_ea + 0x78) == (1700000000ULL + 62135596800ULL) * 1000000ULL);
    assert(vm_read64(rank_ea + 128 + 0x70) == 42000ULL);
    assert(vm_read64(rank_ea + 128 + 0x78) == 0ULL);  /* clamped safely */
    for (int i = 0; i < 64; i++) assert(vm_base[rank_ea + 2 * 128 + i] == 0x5A);

    /* 5. GetRankingByNpIdPcId: 44-byte stride, nonzero pcId rejection (Finding #3) */
    u32 id_arr_ea = 0x20000;
    u32 pr_ea = 0x22000;
    memset(vm_base + id_arr_ea, 0, 2 * 44);
    memcpy(vm_base + id_arr_ea + 0 * 44, "ChiefMerc", 9);
    vm_write32(id_arr_ea + 0 * 44 + 36, 0);
    memcpy(vm_base + id_arr_ea + 1 * 44, "ChiefMerc", 9);
    vm_write32(id_arr_ea + 1 * 44 + 36, 1); /* distinct nonzero pcId */

    memset(&ctx, 0, sizeof(ctx));
    ctx.gpr[1] = sp;
    ctx.gpr[3] = (u64)trans;
    ctx.gpr[4] = 1;
    ctx.gpr[5] = id_arr_ea;
    ctx.gpr[6] = 2 * 44;
    ctx.gpr[7] = pr_ea;
    ctx.gpr[8] = 2 * 136;
    ctx.gpr[9] = 0;
    ctx.gpr[10] = 0;
    vm_write64(sp + 112 + 8 * (11 - 9), 2);
    vm_write64(sp + 112 + 8 * (12 - 9), last_sort_ea);
    vm_write64(sp + 112 + 8 * (13 - 9), total_ea);

    /* Nonzero pcId must be explicitly rejected rather than aliasing pcId 0 */
    by_npid_pcid_async(&ctx);
    assert((u32)ctx.gpr[3] == 0x8002A104u);

    /* Undersized idArray must be rejected */
    vm_write32(id_arr_ea + 1 * 44 + 36, 0);
    memcpy(vm_base + id_arr_ea + 1 * 44, "TestRaven", 9);
    ctx.gpr[3] = (u64)trans;
    ctx.gpr[6] = 44; /* needs 88 */
    by_npid_pcid_async(&ctx);
    assert((u32)ctx.gpr[3] == 0x8002A1A7u);

    /* Valid 44-byte stride with pcId=0 */
    ctx.gpr[3] = (u64)trans;
    ctx.gpr[6] = 2 * 44;
    by_npid_pcid_async(&ctx);
    assert((s32)ctx.gpr[3] == 0);
    assert(s_req_type == PSNR_GET_RANKING_BY_ID && s_req_len == 6 + 32);
    assert(memcmp(s_req_body + 6, "ChiefMerc\0\0\0\0\0\0\0", 16) == 0);
    assert(memcmp(s_req_body + 22, "TestRaven\0\0\0\0\0\0\0", 16) == 0);

    /* 6. CensorCommentAsync while transaction is PENDING must return BUSY & NOT clobber reply (Finding #5) */
    u32 cmt_ea = 0x25000;
    strcpy((char*)(vm_base + cmt_ea), "Good match");
    assert((u32)sceNpScoreCensorCommentAsync(trans, cmt_ea, 0, 0) == 0x8002A1ABu);

    /* Complete the pending ByNpIdPcId reply cleanly */
    p = psnr_put32(pop_msg, 2);
    p = psnr_put16(p, 2);
    p = append_rank_entry(p, 1, "ChiefMerc", 98500, "", 1700000000ULL);
    p = append_rank_entry(p, 0, "TestRaven", 0, "", 0);
    deliver_reply(PSNR_RANKING, pop_msg, (uint32_t)(p - pop_msg));
    assert(sceNpScorePollAsync(trans, res_ea) == 0);
    assert(vm_read32(res_ea) == 2u);
    assert(vm_read32(pr_ea + 0) == 1u);
    assert(vm_read32(pr_ea + 8 + 0x60) == 1u);
    assert(vm_read64(pr_ea + 8 + 0x70) == 98500ULL);
    assert(vm_read32(pr_ea + 136 + 0) == 0u);

    /* CensorComment validation: invalid id, NULL, bad option, unterminated, valid */
    assert((u32)sceNpScoreCensorComment(999, cmt_ea, 0) == 0x8002A1A3u);
    assert((u32)sceNpScoreCensorComment(trans, 0, 0) == 0x8002A104u);
    assert((u32)sceNpScoreCensorComment(trans, cmt_ea, 1) == 0x8002A104u);
    memset(vm_base + cmt_ea + 128, 'A', 64); /* unterminated 64 bytes */
    assert((u32)sceNpScoreCensorComment(trans, cmt_ea + 128, 0) == 0x8002A104u);
    assert(sceNpScoreCensorCommentAsync(trans, cmt_ea, 0, 0) == CELL_OK);
    assert(sceNpScorePollAsync(trans, res_ea) == 0 && vm_read32(res_ea) == 0u);
    assert(sceNpScoreCensorComment(trans, cmt_ea, 0) == CELL_OK);

    assert(sceNpScoreDestroyTransactionCtx(trans) == CELL_OK);
    assert(sceNpScoreDestroyTitleCtx(title) == CELL_OK);
    printf("  [PASS] test_np_score\n");
}

static void test_np_matching2_and_np(void)
{
    assert(sceNpInit(65536, NULL) == CELL_OK);
    u32 av_ea = 0x30000;
    memset(vm_base + av_ea, 0xAA, sizeof(SceNpAvatarUrl));
    assert((u32)sceNpManagerGetAvatarUrl(NULL) == 0x8002AA03u);
    assert(sceNpManagerGetAvatarUrl((SceNpAvatarUrl*)(uintptr_t)av_ea) == CELL_OK);
    for (size_t i = 0; i < sizeof(SceNpAvatarUrl); i++) assert(vm_base[av_ea + i] == 0);
    assert((u32)sceNpDrmIsAvailable(NULL, NULL) == 0x8002AA03u);
    assert(sceNpDrmIsAvailable(NULL, (const char*)(uintptr_t)av_ea) == CELL_OK);

    u32 mem_ea = 0x31000;
    assert((u32)sceNpMatching2GetMemoryInfo(mem_ea) == 0x80022303u); /* NOT_INITIALIZED */
    assert(sceNpMatching2Init2(0, 0, 0) == CELL_OK);
    assert((u32)sceNpMatching2GetMemoryInfo(0) == 0x8002230Au);      /* INVALID_ARGUMENT */
    assert((u32)sceNpMatching2GetMemoryInfo(0xFFFFFFFCu) == 0x8002230Au); /* wrap guard */
    assert(sceNpMatching2GetMemoryInfo(mem_ea) == CELL_OK);
    assert(vm_read32(mem_ea + 0) == 131072u);
    assert(vm_read32(mem_ea + 4) == 4096u);
    assert(vm_read32(mem_ea + 8) == 8192u);

    u32 comm_ea = 0x31100, ctx_ea = 0x31120, opt_ea = 0x31130, reqid_ea = 0x31140, buf_ea = 0x32000;
    memcpy(vm_base + comm_ea, "NPWR03050", 9);
    assert(sceNpMatching2CreateContext(0, comm_ea, 0, ctx_ea, 0) == CELL_OK);
    u16 ctx = vm_read16(ctx_ea);
    vm_write32(opt_ea, 0xCAFE);
    assert(sceNpMatching2ContextStartAsync(ctx, 0) == CELL_OK);

    assert((u32)sceNpMatching2GrantRoomOwner(ctx, 0, opt_ea, reqid_ea) == 0x8002232Du);

    assert(sceNpMatching2GetWorldInfoList(ctx, 0, opt_ea, reqid_ea) == CELL_OK);
    assert(s_cb_opd == 0xCAFEu);
    u32 ev_key = (u32)s_cb_args[3];
    u32 ev_sz  = (u32)s_cb_args[5];
    assert(ev_key != 0 && ev_sz == 8u + 2u * 60u);
    assert(sceNpMatching2GetEventData(ctx, ev_key, buf_ea, 4096) == (s32)ev_sz);
    u32 world_ptr = vm_read32(buf_ea + 0);
    assert(vm_read32(buf_ea + 4) == 2u);
    assert(vm_read32(world_ptr + 0) == 65537u);
    assert(vm_read32(world_ptr + 60) == 65538u);
    assert(sceNpMatching2ClearEventData(ctx, ev_key) == CELL_OK);
    assert((u32)sceNpMatching2GetEventData(ctx, ev_key, buf_ea, 4096) == 0x80022339u);
    assert(sceNpMatching2ClearEventData(ctx, ev_key) == CELL_OK);

    /* LeaveRoom when not in a room MUST return SCE_NP_MATCHING2_ERROR_ROOM_NOT_FOUND (0x80022335)
     * synchronously (required by ACV Team Session QuickJoin before falling back to CreateJoinRoom). */
    {
        u32 lr_req = 0x35000u, lr_tid = 0x35040u;
        memset(vm_base + lr_req, 0, 16);
        assert((u32)sceNpMatching2LeaveRoom(ctx, lr_req, 0u, lr_tid) == 0x80022335u);
    }

    /* Guest NULL pointers MUST return SCE_NP_ERROR_INVALID_ARGUMENT before
     * GUEST_PTR() translation and MUST NOT overwrite vm_base + 0 (Patch 0098). */
    {
        uint8_t saved0[64];
        memcpy(saved0, vm_base, sizeof(saved0));
        memset(vm_base, 0x5A, sizeof(saved0));
        assert((u32)sceNpGetOnlineId(0, NULL) == (u32)SCE_NP_ERROR_INVALID_ARGUMENT);
        assert((u32)sceNpGetOnlineName(0, NULL) == (u32)SCE_NP_ERROR_INVALID_ARGUMENT);
        assert((u32)sceNpGetUserProfile(0, NULL) == (u32)SCE_NP_ERROR_INVALID_ARGUMENT);
        for (size_t i = 0; i < sizeof(saved0); ++i) assert(vm_base[i] == 0x5A);
        memcpy(vm_base, saved0, sizeof(saved0));
    }

    /* Post-termination MUST return NOT_INITIALIZED even without DestroyContext (Finding #8) */
    assert(sceNpMatching2Term2() == CELL_OK);
    assert((u32)sceNpMatching2ClearEventData(ctx, ev_key) == 0x80022303u);
    assert((u32)sceNpMatching2GetMemoryInfo(mem_ea) == 0x80022303u);
    assert((u32)sceNpMatching2Term2() == 0x80022303u);
    assert(sceNpTerm() == CELL_OK);
    printf("  [PASS] test_np_matching2_and_np\n");
}

static void* voice_race_worker(void* arg)
{
    int idx = *(int*)arg;
    u32 id_ea  = 0x42000u + (u32)idx * 16u;
    u32 key_ea = id_ea + 8u;
    for (int i = 0; i < 40; i++) {
        (void)cellVoiceInit(NULL);
        if (cellVoiceCreateNotifyEventQueue((u32*)(uintptr_t)id_ea, (u64*)(uintptr_t)key_ea) == CELL_OK) {
            u64 k = vm_read64(key_ea);
            (void)cellVoiceSetNotifyEventQueue(k, (u64)i);
            (void)cellVoiceRemoveNotifyEventQueue(k);
        }
        if ((i & 3) == 3) (void)cellVoiceEnd();
    }
    return NULL;
}

static void test_cell_voice_queues(void)
{
    u32 id_ea = 0x40000, key_ea = 0x40008;
    assert((u32)cellVoiceCreateNotifyEventQueue((u32*)(uintptr_t)id_ea, (u64*)(uintptr_t)key_ea) == 0x80310801u);
    assert((u32)cellVoiceSetNotifyEventQueue(0, 0) == 0x80310801u);
    assert(cellVoiceInit(NULL) == CELL_OK);
    assert((u32)cellVoiceInit(NULL) == 0x80310802u);
    assert((u32)cellVoiceCreateNotifyEventQueue(NULL, (u64*)(uintptr_t)key_ea) == 0x80310805u);

    /* Nonexistent and zero keys MUST fail with CELL_VOICE_ERROR_EVENT_QUEUE (0x8031080F) (Finding #9) */
    assert((u32)cellVoiceSetNotifyEventQueue(0, 0x2694) == 0x8031080Fu);
    assert((u32)cellVoiceSetNotifyEventQueue(0xDEADBEEF12345678ULL, 0x2694) == 0x8031080Fu);

    assert(cellVoiceCreateNotifyEventQueue((u32*)(uintptr_t)id_ea, (u64*)(uintptr_t)key_ea) == CELL_OK);
    u32 q1 = vm_read32(id_ea);
    u64 k1 = vm_read64(key_ea);
    assert(q1 == 10u && k1 == 0x8000564F00000001ULL);

    /* FIFO registration preserves repeated keys with distinct sources; Remove removes them */
    assert(cellVoiceSetNotifyEventQueue(k1, 0x2694) == CELL_OK);
    assert(cellVoiceSetNotifyEventQueue(k1, 0x9999) == CELL_OK);
    assert(cellVoiceRemoveNotifyEventQueue(k1) == CELL_OK);
    assert((u32)cellVoiceRemoveNotifyEventQueue(k1) == 0x8031080Fu);
    assert(cellVoiceEnd() == CELL_OK);

    /* Re-init continues monotonic keys */
    assert(cellVoiceInit(NULL) == CELL_OK);
    assert(cellVoiceCreateNotifyEventQueue((u32*)(uintptr_t)id_ea, (u64*)(uintptr_t)key_ea) == CELL_OK);
    u64 k2 = vm_read64(key_ea);
    assert(k2 == 0x8000564F00000002ULL && k2 != k1);
    assert(cellVoiceEnd() == CELL_OK);

    /* Concurrent Init/End/Create/Set/Remove stress test (Finding #7) */
    pthread_t th[4];
    int tids[4] = { 0, 1, 2, 3 };
    for (int i = 0; i < 4; i++) assert(pthread_create(&th[i], NULL, voice_race_worker, &tids[i]) == 0);
    for (int i = 0; i < 4; i++) assert(pthread_join(th[i], NULL) == 0);
    (void)cellVoiceEnd();
    printf("  [PASS] test_cell_voice_queues\n");
}

static void test_np_online_ticket(void)
{
    assert(sceNpInit(0x10000, NULL) == CELL_OK);

    u32 svc_ea    = 0x50000u;
    u32 cookie_ea = 0x50100u;
    u32 size_ea   = 0x50200u;
    u32 buf_ea    = 0x50300u;
    strcpy((char*)(vm_base + svc_ea), "UP0700-BLUS30516_00");
    for (u32 i = 0; i < 33u; i++) vm_base[cookie_ea + i] = (u8)(0x40u + i);

    /* Signed-out path preserves SCE_NP_ERROR_OFFLINE */
    s_mock_signed_in = 0;
    assert((u32)sceNpManagerRequestTicket2(NULL, NULL, (const char*)(uintptr_t)svc_ea,
                                           (const void*)(uintptr_t)cookie_ea, 33u, NULL, 0)
           == SCE_NP_ERROR_OFFLINE);
    assert((u32)sceNpManagerGetTicket(NULL, (u32*)(uintptr_t)size_ea) == SCE_NP_ERROR_INVALID_STATE);
    assert((u32)sceNpManagerGetEntitlementIdList(NULL, 0) == SCE_NP_ERROR_OFFLINE);
    assert((u32)sceNpManagerGetEntitlementById(NULL, NULL) == SCE_NP_ERROR_OFFLINE);

    /* Signed-in path generates v3.0 TLV ticket and fires event 255 */
    s_mock_signed_in = 1;
    s_cb_opd = 0;
    memset(s_cb_args, 0, sizeof(s_cb_args));
    assert(sceNpManagerRegisterCallback((SceNpManagerCallback)(uintptr_t)0x01C01234u,
                                        (void*)(uintptr_t)0x00023456u) == CELL_OK);
    s_cb_opd = 0;
    memset(s_cb_args, 0, sizeof(s_cb_args));
    assert(sceNpManagerRequestTicket2(NULL, NULL, (const char*)(uintptr_t)svc_ea,
                                      (const void*)(uintptr_t)cookie_ea, 33u, NULL, 0)
           == CELL_OK);
    assert(s_cb_opd == 0x01C01234u);
    assert(s_cb_args[0] == (u64)SCE_NP_MANAGER_EVENT_GOT_TICKET);
    assert(s_cb_args[1] > 100u && s_cb_args[1] < 2048u);
    assert(s_cb_args[2] == 0x00023456u);

    /* Size query */
    vm_write32(size_ea, 0u);
    assert(sceNpManagerGetTicket(NULL, (u32*)(uintptr_t)size_ea) == CELL_OK);
    u32 tlen = vm_read32(size_ea);
    assert(tlen == (u32)s_cb_args[1]);

    /* Undersized buffer rejected with required size written back */
    vm_write32(size_ea, 16u);
    assert((u32)sceNpManagerGetTicket((void*)(uintptr_t)buf_ea, (u32*)(uintptr_t)size_ea)
           == SCE_NP_ERROR_INSUFFICIENT_BUFFER);
    assert(vm_read32(size_ea) == tlen);

    /* Full ticket copy + TLV structure check (matches overedv-world TicketOnlineID) */
    vm_write32(size_ea, 1024u);
    assert(sceNpManagerGetTicket((void*)(uintptr_t)buf_ea, (u32*)(uintptr_t)size_ea) == CELL_OK);
    assert(vm_read32(size_ea) == tlen);
    const u8* t = vm_base + buf_ea;
    assert(t[0] == 0x30u && t[1] == 0x00u);
    u32 body_total = ((u32)t[4] << 24) | ((u32)t[5] << 16) | ((u32)t[6] << 8) | (u32)t[7];
    assert(body_total == tlen - 8u);
    u16 sec_type = (u16)(((u16)t[8] << 8) | t[9]);
    u16 sec_len  = (u16)(((u16)t[10] << 8) | t[11]);
    assert(sec_type == 0x3000u && (u32)sec_len + 12u <= tlen);
    const u8* p = t + 12u;
    const u8* end = p + sec_len;
    int found_id = 0, found_cookie = 0;
    for (int idx = 0; p + 4u <= end; idx++) {
        u16 itype = (u16)(((u16)p[0] << 8) | p[1]);
        u16 ilen  = (u16)(((u16)p[2] << 8) | p[3]);
        p += 4u;
        assert(p + ilen <= end);
        if (idx == 5) {
            assert(itype == 4u && ilen == strlen("TestRaven") + 1u);
            assert(memcmp(p, "TestRaven", ilen) == 0);
            found_id = 1;
        }
        if (idx == 10) {
            assert(itype == 8u && ilen == 33u);
            assert(memcmp(p, vm_base + cookie_ea, 33u) == 0);
            found_cookie = 1;
        }
        p += ilen;
    }
    assert(found_id && found_cookie);

    /* Entitlements: 0 items in list, NOT_FOUND on single lookup */
    assert(sceNpManagerGetEntitlementIdList(NULL, 0) == 0);
    assert((u32)sceNpManagerGetEntitlementById(NULL, NULL) == SCE_NP_ERROR_ID_NOT_FOUND);

    /* RPCN signed-ticket passthrough path */
    s_mock_rpcn_ticket_mode = 1;
    memset(s_mock_rpcn_ticket, 0x5Au, sizeof(s_mock_rpcn_ticket));
    s_mock_rpcn_ticket[0] = 0x21u; s_mock_rpcn_ticket[1] = 0x01u;
    s_mock_rpcn_ticket_len = 48u;
    s_cb_opd = 0;
    memset(s_cb_args, 0, sizeof(s_cb_args));
    assert(sceNpManagerRequestTicket2(NULL, NULL, (const char*)(uintptr_t)svc_ea,
                                      (const void*)(uintptr_t)cookie_ea, 33u, NULL, 0) == CELL_OK);
    assert(s_cb_args[0] == (u64)SCE_NP_MANAGER_EVENT_GOT_TICKET && s_cb_args[1] == 48u);
    vm_write32(size_ea, 1024u);
    assert(sceNpManagerGetTicket((void*)(uintptr_t)buf_ea, (u32*)(uintptr_t)size_ea) == CELL_OK);
    assert(vm_read32(size_ea) == 48u && memcmp(vm_base + buf_ea, s_mock_rpcn_ticket, 48u) == 0);

    /* RPCN ticket failure fails closed with SCE_NP_ERROR_OFFLINE AND invalidates
     * any previously cached ticket so GetTicket cannot return stale credentials. */
    s_mock_rpcn_ticket_mode = -1;
    s_cb_opd = 0;
    assert((u32)sceNpManagerRequestTicket2(NULL, NULL, (const char*)(uintptr_t)svc_ea,
                                           (const void*)(uintptr_t)cookie_ea, 33u, NULL, 0)
           == SCE_NP_ERROR_OFFLINE);
    assert(s_cb_opd == 0u);
    vm_write32(size_ea, 1024u);
    assert((u32)sceNpManagerGetTicket((void*)(uintptr_t)buf_ea, (u32*)(uintptr_t)size_ea)
           == SCE_NP_ERROR_INVALID_STATE);
    s_mock_rpcn_ticket_mode = 0;

    /* Invalid control characters in serviceId are rejected */
    {
        u32 bad_svc_ea = 0x24100u;
        memcpy(vm_base + bad_svc_ea, "BAD\nSVC", 8);
        assert((u32)sceNpManagerRequestTicket2(NULL, NULL, (const char*)(uintptr_t)bad_svc_ea,
                                               NULL, 0u, NULL, 0)
               == SCE_NP_ERROR_INVALID_ARGUMENT);
    }

    /* Unregister clears callback OPD so stale callback is not queued */
    assert(sceNpManagerUnregisterCallback() == CELL_OK);
    s_cb_opd = 0;
    assert(sceNpManagerRequestTicket2(NULL, NULL, NULL, NULL, 0u, NULL, 0) == CELL_OK);
    assert(s_cb_opd == 0u);

    assert(sceNpTerm() == CELL_OK);
    printf("  [PASS] test_np_online_ticket\n");
}

static void test_np_matching2_abi_and_signaling(void)
{
    unsetenv("PS3_NP_SIGNALING_DELAY_MS");
    s_mock_rpcn_ticket_mode = 1; /* enables np_psnr_is_rpcn() == 1 */
    s_mock_peer_connected = 0;
    s_mock_world_id = 65538u;

    assert(sceNpInit(65536, NULL) == CELL_OK);
    assert(sceNpMatching2Init2(0, 0, 0) == CELL_OK);
    assert(s_mock_sig_pending_fn != NULL);

    u32 comm_ea = 0x36000u, ctx_ea = 0x36020u, opt_ea = 0x36030u, reqid_ea = 0x36040u;
    u32 req_ea = 0x36100u, buf_ea = 0x37000u;
    memcpy(vm_base + comm_ea, "NPWR03050", 9);
    assert(sceNpMatching2CreateContext(0, comm_ea, 0, ctx_ea, 0) == CELL_OK);
    u16 ctx = vm_read16(ctx_ea);
    vm_write32(opt_ea, 0xCAFEu);
    assert(sceNpMatching2ContextStartAsync(ctx, 0) == CELL_OK);
    assert(sceNpMatching2RegisterRoomEventCallback(ctx, 0x1100u, 0xA1u) == CELL_OK);
    assert(sceNpMatching2RegisterSignalingCallback(ctx, 0x5100u, 0xA2u) == CELL_OK);

    /* Join room 3 with no explicit worldId in JoinRoomRequest; worldId 65538 must propagate. */
    memset(vm_base + req_ea, 0, 64);
    vm_write64(req_ea, 3ull);
    assert(sceNpMatching2JoinRoom(ctx, req_ea, opt_ea, reqid_ea) == CELL_OK);

    /* Synthesize PSNR_ROOM_JOINED with 2 room internal attrs (0x57, 0x58) and
     * 2 members: Kryptonaut (16, owner, 198.51.100.10:3658, bin attr 0x59) and Enkidu (33, me). */
    u8 r[256], *w = r;
    w = psnr_put64(w, 3ull);
    w = psnr_put16(w, 33u);     /* me */
    w = psnr_put16(w, 16u);     /* owner */
    *w++ = 20u;                 /* maxSlot */
    w = psnr_put32(w, 0x80000000u);
    w = psnr_put16(w, 0u);      /* external attrs: 0 bytes */
    /* internal room bin attrs: (id:u16 | kind:u8 | len:u16 | bytes) x2 -> 10B */
    w = psnr_put16(w, 10u);
    w = psnr_put16(w, 0x57u); *w++ = 1u; w = psnr_put16(w, 0u);
    w = psnr_put16(w, 0x58u); *w++ = 1u; w = psnr_put16(w, 0u);
    *w++ = 2u;                  /* 2 members */
    /* Member 16: Kryptonaut (owner), bin attr 0x59 len=3 "xyz" -> 5 + 3 = 8B */
    w = psnr_put16(w, 16u); w = psnr_put32(w, 1001u);
    memset(w, 0, 16); memcpy(w, "Kryptonaut", 10); w += 16;
    *w++ = 198u; *w++ = 51u; *w++ = 100u; *w++ = 10u; w = psnr_put16(w, 3658u); *w++ = 1u;
    w = psnr_put16(w, 8u);
    w = psnr_put16(w, 0x59u); *w++ = 1u; w = psnr_put16(w, 3u); memcpy(w, "xyz", 3); w += 3;
    /* Member 33: Enkidu (me), bin attr 0x59 len=0 -> 5B */
    w = psnr_put16(w, 33u); w = psnr_put32(w, 1002u);
    memset(w, 0, 16); memcpy(w, "Enkidu", 6); w += 16;
    *w++ = 198u; *w++ = 51u; *w++ = 100u; *w++ = 11u; w = psnr_put16(w, 3658u); *w++ = 0u;
    w = psnr_put16(w, 5u);
    w = psnr_put16(w, 0x59u); *w++ = 1u; w = psnr_put16(w, 0u);

    deliver_reply(PSNR_ROOM_JOINED, r, (u32)(w - r));
    assert(s_cb_opd == 0xCAFEu && s_cb_args[2] == 0x0102u && s_cb_args[4] == 0u);
    u32 ev_key = (u32)s_cb_args[3];
    assert(sceNpMatching2GetEventData(ctx, ev_key, buf_ea, 4096u) > 0);

    /* Verify exact PS3 SDK SceNpMatching2RoomDataInternal (80 B) & RoomBinAttrInternal (24 B) */
    u32 rd = vm_read32(buf_ea);
    assert(vm_read32(rd + 4) == 65538u);           /* worldId propagated */
    assert(vm_read64(rd + 16) == 3ull);            /* roomId */
    assert(vm_read32(rd + 32) == 20u);             /* maxSlot */
    assert(vm_read32(rd + 40) == 2u);              /* membersNum */
    assert(vm_read32(rd + 68) == 2u);              /* roomBinAttrInternalNum */
    u32 rba = vm_read32(rd + 64);
    assert(rba != 0u);
    assert(vm_read16(rba + 8) == 16u && vm_read16(rba + 12) == 0x57u && vm_read32(rba + 16) != 0u && vm_read32(rba + 20) == 0u);
    assert(vm_read16(rba + 24 + 8) == 16u && vm_read16(rba + 24 + 12) == 0x58u && vm_read32(rba + 24 + 20) == 0u);
    assert(vm_read8(rd + 72) == 1u);               /* signalingOptParam.type == MESH */

    /* Verify exact PS3 SDK SceNpMatching2RoomMemberDataInternal (80 B) & RoomMemberBinAttrInternal (24 B) */
    u32 owner_m = vm_read32(rd + 48);
    u32 me_m    = vm_read32(rd + 44);
    assert(owner_m != 0u && me_m != 0u && owner_m != me_m);
    assert(vm_read16(owner_m + 56) == 16u);
    assert(vm_read32(owner_m + 60) == 0u);          /* roomGroup == NULL (not polluted by flagAttr) */
    assert(vm_read8(owner_m + 64) == 2u);           /* natType == 2 */
    assert(vm_read32(owner_m + 68) == 0x80000000u); /* flagAttr == OWNER */
    assert(vm_read32(owner_m + 76) == 1u);          /* roomMemberBinAttrInternalNum */
    u32 mba = vm_read32(owner_m + 72);
    assert(mba != 0u && vm_read16(mba + 8) == 0x59u && vm_read32(mba + 16) == 3u);
    assert(memcmp(vm_base + vm_read32(mba + 12), "xyz", 3) == 0);

    assert(vm_read16(me_m + 56) == 33u);
    assert(vm_read32(me_m + 60) == 0u);
    assert(vm_read8(me_m + 64) == 2u);
    assert(vm_read32(me_m + 68) == 0u);             /* non-owner flagAttr == 0 */
    assert(vm_read32(me_m + 76) == 1u);
    u32 me_mba = vm_read32(me_m + 72);
    assert(me_mba != 0u && vm_read16(me_mba + 8) == 0x59u && vm_read32(me_mba + 12) != 0u && vm_read32(me_mba + 16) == 0u);
    assert(sceNpMatching2ClearEventData(ctx, ev_key) == CELL_OK);

    /* Verify pre-established game-packet gate blocks peer 16 until SIG_EV_Established fires */
    const uint8_t peer16_ip[4] = { 198, 51, 100, 10 };
    const uint8_t other_ip[4]  = { 198, 51, 100, 99 };
    assert(s_mock_sig_pending_fn(peer16_ip, 3658u) == 1);
    assert(s_mock_sig_pending_fn(peer16_ip, 3659u) == 0);
    assert(s_mock_sig_pending_fn(other_ip, 3658u) == 0);

    /* Not yet connected on RPCN SIGN v3 -> must stay pending across pump */
    s_cb_opd = 0;
    np_psnr_pump();
    assert(s_cb_opd == 0u);
    assert(s_mock_sig_pending_fn(peer16_ip, 3658u) == 1);

    /* Connected immediately, before 25ms join-callback floor -> still pending */
    s_mock_peer_connected = 1;
    np_psnr_pump();
    assert(s_cb_opd == 0u);

    /* After 35ms (well below the 1000ms blackout!) -> fires SIG_EV_Established immediately */
    usleep(35000);
    np_psnr_pump();
    assert(s_cb_opd == 0x5100u && s_cb_args[2] == 16u && s_cb_args[3] == 0x5102u);
    assert(s_mock_sig_pending_fn(peer16_ip, 3658u) == 0);

    /* Explicit PS3_NP_SIGNALING_DELAY_MS override must still be respected even when RPCN connected */
    setenv("PS3_NP_SIGNALING_DELAY_MS", "500", 1);
    w = r;
    w = psnr_put64(w, 3ull);
    w = psnr_put16(w, 44u); w = psnr_put32(w, 1003u);
    memset(w, 0, 16); memcpy(w, "Nineball", 8); w += 16;
    *w++ = 198u; *w++ = 51u; *w++ = 100u; *w++ = 20u; w = psnr_put16(w, 3659u); *w++ = 0u;
    w = psnr_put16(w, 0u);
    psnr_msg push = { PSNR_MEMBER_JOINED, 0, r, (u32)(w - r) };
    assert(s_mock_push_fn != NULL);
    s_mock_push_fn(&push);
    assert(s_cb_opd == 0x1100u && s_cb_args[2] == 0x1101u);
    const uint8_t peer44_ip[4] = { 198, 51, 100, 20 };
    assert(s_mock_sig_pending_fn(peer44_ip, 3659u) == 1);
    usleep(35000);
    s_cb_opd = 0;
    np_psnr_pump();
    assert(s_cb_opd == 0u); /* 500ms override honored */
    assert(s_mock_sig_pending_fn(peer44_ip, 3659u) == 1);

    /* Termination clears pending signaling gate cleanly */
    assert(sceNpMatching2Term2() == CELL_OK);
    assert(s_mock_sig_pending_fn == NULL);
    assert(sceNpTerm() == CELL_OK);
    unsetenv("PS3_NP_SIGNALING_DELAY_MS");
    s_mock_rpcn_ticket_mode = 0;
    s_mock_peer_connected = 0;
    printf("  [PASS] test_np_matching2_abi_and_signaling\n");
}

static void test_np_matching2_multiroom_and_search(void)
{
    s_mock_signed_in = 1;
    s_mock_rpcn_ticket_mode = 1;
    s_mock_peer_connected = 1;
    unsetenv("PS3_NP_SIGNALING_DELAY_MS");

    assert(sceNpInit(0x10000, NULL) == CELL_OK);
    assert(sceNpMatching2Init2(0x10000, 1000, 0) == CELL_OK);

    u32 comm_ea = 0x60000u, ctx_out = 0x60020u, opt_ea = 0x60040u;
    memcpy(vm_base + comm_ea, "NPWR03050", 9);
    vm_base[comm_ea + 9] = 0;
    vm_base[comm_ea + 10] = 0;
    assert(sceNpMatching2CreateContext(0, comm_ea, 0, ctx_out, 0) == CELL_OK);
    u16 ctx = vm_read16(ctx_out);
    assert(sceNpMatching2ContextStart(ctx) == CELL_OK);
    vm_write32(opt_ea, 0x01C04444u);
    vm_write32(opt_ea + 4, 0u);
    assert(sceNpMatching2SetDefaultRequestOptParam(ctx, opt_ea) == CELL_OK);
    assert(sceNpMatching2RegisterRoomEventCallback(ctx, 0x1100u, 0u) == CELL_OK);
    assert(sceNpMatching2RegisterSignalingCallback(ctx, 0x5100u, 0u) == CELL_OK);

    /* 1. Join Team Room 100 (world 65537) */
    u32 jreq = 0x61000u, jtid = 0x61040u;
    memset(vm_base + jreq, 0, 48);
    vm_write64(jreq, 100ull);
    assert(sceNpMatching2JoinRoom(ctx, jreq, 0u, jtid) == CELL_OK);
    u8 r[256]; u8* w = r;
    w = psnr_put64(w, 100ull);
    w = psnr_put16(w, 2u); w = psnr_put16(w, 1u); *w++ = 20u; w = psnr_put32(w, 0u);
    w = psnr_put16(w, 0u); w = psnr_put16(w, 0u); *w++ = 2u;
    /* member 1 (Enkidu) */
    w = psnr_put16(w, 1u); w = psnr_put32(w, 101u);
    memset(w, 0, 16); memcpy(w, "Enkidu", 6); w += 16;
    *w++ = 198u; *w++ = 51u; *w++ = 100u; *w++ = 11u; w = psnr_put16(w, 3658u); *w++ = 1u; w = psnr_put16(w, 0u);
    /* member 2 (me) */
    w = psnr_put16(w, 2u); w = psnr_put32(w, 102u);
    memset(w, 0, 16); memcpy(w, "Gilgamesh", 9); w += 16;
    *w++ = 198u; *w++ = 51u; *w++ = 100u; *w++ = 12u; w = psnr_put16(w, 3658u); *w++ = 0u; w = psnr_put16(w, 0u);
    deliver_reply(PSNR_ROOM_JOINED, r, (u32)(w - r));

    /* 2. Simultaneously join Sortie Room 200 (world 65538) WITHOUT leaving Room 100! */
    vm_write64(jreq, 200ull);
    assert(sceNpMatching2JoinRoom(ctx, jreq, 0u, jtid) == CELL_OK);
    w = r;
    w = psnr_put64(w, 200ull);
    w = psnr_put16(w, 9u); w = psnr_put16(w, 8u); *w++ = 8u; w = psnr_put32(w, 0u);
    w = psnr_put16(w, 0u); w = psnr_put16(w, 0u); *w++ = 2u;
    /* member 8 (Humbaba) */
    w = psnr_put16(w, 8u); w = psnr_put32(w, 103u);
    memset(w, 0, 16); memcpy(w, "Humbaba", 7); w += 16;
    *w++ = 198u; *w++ = 51u; *w++ = 100u; *w++ = 13u; w = psnr_put16(w, 3658u); *w++ = 1u; w = psnr_put16(w, 0u);
    /* member 9 (me) */
    w = psnr_put16(w, 9u); w = psnr_put32(w, 102u);
    memset(w, 0, 16); memcpy(w, "Gilgamesh", 9); w += 16;
    *w++ = 198u; *w++ = 51u; *w++ = 100u; *w++ = 12u; w = psnr_put16(w, 3658u); *w++ = 0u; w = psnr_put16(w, 0u);
    deliver_reply(PSNR_ROOM_JOINED, r, (u32)(w - r));

    /* Both rooms MUST report active signaling connection status concurrently! */
    u32 st_ea = 0x62000u, ip_ea = 0x62004u, pt_ea = 0x62008u;
    assert(sceNpMatching2SignalingGetConnectionStatus(ctx, 100ull, 1u, st_ea, ip_ea, pt_ea) == CELL_OK);
    assert(vm_read32(st_ea) == 2u && vm_base[ip_ea + 3] == 11u && vm_read16(pt_ea) == 3658u);
    assert(sceNpMatching2SignalingGetConnectionStatus(ctx, 200ull, 8u, st_ea, ip_ea, pt_ea) == CELL_OK);
    assert(vm_read32(st_ea) == 2u && vm_base[ip_ea + 3] == 13u && vm_read16(pt_ea) == 3658u);

    /* 3. Leave Sortie Room 200 -> Room 200 goes inactive, Team Room 100 MUST remain 100% active! */
    u32 lreq = 0x61100u;
    memset(vm_base + lreq, 0, 32);
    vm_write64(lreq, 200ull);
    assert(sceNpMatching2LeaveRoom(ctx, lreq, 0u, jtid) == CELL_OK);
    deliver_reply(PSNR_OK, NULL, 0u);
    assert(sceNpMatching2SignalingGetConnectionStatus(ctx, 200ull, 8u, st_ea, ip_ea, pt_ea) == CELL_OK);
    assert(vm_read32(st_ea) == 0u);
    assert(sceNpMatching2SignalingGetConnectionStatus(ctx, 100ull, 1u, st_ea, ip_ea, pt_ea) == CELL_OK);
    assert(vm_read32(st_ea) == 2u && vm_base[ip_ea + 3] == 11u);

    /* Leaving Team Room 100 afterwards MUST also succeed (never bogus ROOM_NOT_FOUND)! */
    vm_write64(lreq, 100ull);
    assert(sceNpMatching2LeaveRoom(ctx, lreq, 0u, jtid) == CELL_OK);
    deliver_reply(PSNR_OK, NULL, 0u);

    /* 4. SearchRoom: 32-byte zero-ext-attr room entry & NAT_TYPE_RESTRICTION (0x04000000) filter mask */
    u32 sreq = 0x63000u, sbuf = 0x64000u;
    memset(vm_base + sreq, 0, 56);
    vm_write32(sreq + 4, 65537u);
    vm_write32(sreq + 16, 1u);
    vm_write32(sreq + 20, 20u);
    vm_write32(sreq + 24, 0x04000000u); /* flagFilter: NAT_TYPE_RESTRICTION */
    vm_write32(sreq + 28, 0x04000000u); /* flagAttr: NAT_TYPE_RESTRICTION */
    assert(sceNpMatching2SearchRoom(ctx, sreq, 0u, jtid) == CELL_OK);
    u8 slist[4 + 32];
    w = slist;
    w = psnr_put16(w, 1u); w = psnr_put16(w, 1u);
    w = psnr_put64(w, 555ull);
    memset(w, 0, 16); memcpy(w, "Enkidu", 6); w += 16;
    *w++ = 1u; *w++ = 8u;
    w = psnr_put32(w, 0u); /* room does NOT have NAT_TYPE_RESTRICTION set */
    w = psnr_put16(w, 0u); /* 0-byte external attrs => exact 32-byte entry! */
    assert((size_t)(w - slist) == 36u);
    s_cb_opd = 0;
    deliver_reply(PSNR_ROOM_LIST, slist, (u32)(w - slist));
    assert(s_cb_opd == 0x01C04444u && s_cb_args[2] == 0x0106u);
    u32 ev_key = (u32)s_cb_args[3];
    assert(sceNpMatching2GetEventData(ctx, ev_key, sbuf, 4096u) > 0);
    assert(vm_read32(sbuf + 4) == 1u && vm_read32(sbuf + 8) == 1u); /* total=1, size=1 */
    u32 rde = vm_read32(sbuf + 12);
    assert(rde != 0u && vm_read64(rde + 24) == 555ull);

    assert(sceNpMatching2Term2() == CELL_OK);
    assert(sceNpTerm() == CELL_OK);
    s_mock_rpcn_ticket_mode = 0;
    s_mock_peer_connected = 0;
    printf("  [PASS] test_np_matching2_multiroom_and_search\n");
}

static void test_np_matching2_conquest_wire_fields(void)
{
    assert(sceNp2Init(0, 0) == CELL_OK);
    assert(sceNpMatching2Init2(0, 0, 0) == CELL_OK);
    u32 comm = 0x70000u, ctx_out = 0x70040u;
    memset(vm_base + comm, 0, 16);
    memcpy(vm_base + comm, "NPWR03050", 9);
    assert(sceNpMatching2CreateContext(0, comm, 0, ctx_out, 0) == CELL_OK);
    u16 ctx = vm_read16(ctx_out);

    u32 def_opt = 0x70100u;
    memset(vm_base + def_opt, 0, 24);
    vm_write32(def_opt + 0, 0x01C05555u);
    assert(sceNpMatching2SetDefaultRequestOptParam(ctx, def_opt) == CELL_OK);
    assert(sceNpMatching2RegisterRoomEventCallback(ctx, 0x01C06666u, 0x1234u) == CELL_OK);
    assert(sceNpMatching2ContextStart(ctx) == CELL_OK);

    /* 1. CreateJoinRoom preserves groupConfig, joinRoomGroupLabel, teamId, sigOptParam */
    u32 creq = 0x71000u, gc_ea = 0x71200u, jgl_ea = 0x71300u, sig_ea = 0x71320u, tid_ea = 0x71340u;
    memset(vm_base + creq, 0, 112);
    memset(vm_base + gc_ea, 0, 32);
    vm_write32(gc_ea + 0, 5u);
    vm_write8(gc_ea + 4, 1u);
    memcpy(vm_base + gc_ea + 5, "ATKTEAM1", 8);
    vm_write8(gc_ea + 13, 0u);
    vm_write32(gc_ea + 16, 5u);
    vm_write8(gc_ea + 20, 1u);
    memcpy(vm_base + gc_ea + 21, "DEFTEAM2", 8);
    vm_write8(gc_ea + 29, 1u);
    memcpy(vm_base + jgl_ea, "ATKTEAM1", 8);
    vm_write8(sig_ea + 0, 2u);  /* STAR */
    vm_write8(sig_ea + 1, 1u);
    vm_write16(sig_ea + 2, 1u); /* hubMemberId = 1 */

    vm_write32(creq + 0, 65537u);
    vm_write32(creq + 16, 10u);
    vm_write32(creq + 60, gc_ea);
    vm_write32(creq + 64, 2u);
    vm_write32(creq + 88, jgl_ea);
    vm_write8(creq + 100, 2u);  /* teamId = 2 */
    vm_write32(creq + 104, sig_ea);

    s_mock_has_room_opts = 0;
    s_mock_has_room_meta = 1;
    memset(&s_mock_room_meta, 0, sizeof(s_mock_room_meta));
    s_mock_room_meta.group_count = 2;
    s_mock_room_meta.groups[0].group_id = 1;
    s_mock_room_meta.groups[0].with_label = 1;
    memcpy(s_mock_room_meta.groups[0].label, "ATKTEAM1", 8);
    s_mock_room_meta.groups[0].slot_num = 5;
    s_mock_room_meta.groups[0].cur_member_num = 1;
    s_mock_room_meta.groups[1].group_id = 2;
    s_mock_room_meta.groups[1].with_label = 1;
    s_mock_room_meta.groups[1].with_password = 1;
    memcpy(s_mock_room_meta.groups[1].label, "DEFTEAM2", 8);
    s_mock_room_meta.groups[1].slot_num = 5;
    s_mock_room_meta.sig_type = 2;
    s_mock_room_meta.sig_flag = 1;
    s_mock_room_meta.sig_hub_member_id = 1;
    s_mock_has_member_meta = 1;
    s_mock_member_team_id = 2;
    s_mock_member_group_id = 1;
    s_mock_member_flag_attr = 0x00000010u;

    assert(sceNpMatching2CreateJoinRoom(ctx, creq, 0u, tid_ea) == CELL_OK);
    assert(s_mock_has_room_opts == 1);
    assert(s_mock_room_opts.group_count == 2u);
    assert(s_mock_room_opts.groups[0].slot_num == 5u && memcmp(s_mock_room_opts.groups[0].label, "ATKTEAM1", 8) == 0);
    assert(s_mock_room_opts.groups[1].with_password == 1u);
    assert(s_mock_room_opts.has_join_group_label == 1 && memcmp(s_mock_room_opts.join_group_label, "ATKTEAM1", 8) == 0);
    assert(s_mock_room_opts.team_id == 2u);
    assert(s_mock_room_opts.has_sig_opt == 1 && s_mock_room_opts.sig_type == 2u && s_mock_room_opts.sig_hub_member_id == 1u);

    /* Deliver ROOM_JOINED and inspect RoomDataInternal + RoomMemberDataInternal ABI */
    u8 rj[128];
    u8* w = rj;
    w = psnr_put64(w, 888ull);
    w = psnr_put16(w, 1u); w = psnr_put16(w, 1u);
    *w++ = 10u; w = psnr_put32(w, 0u);
    w = psnr_put16(w, 0u); w = psnr_put16(w, 0u);
    *w++ = 1u;
    w = psnr_put16(w, 1u); w = psnr_put32(w, 42u);
    memset(w, 0, 16); memcpy(w, "TestRaven", 9); w += 16;
    *w++ = 10u; *w++ = 0u; *w++ = 0u; *w++ = 1u;
    w = psnr_put16(w, 3658u); *w++ = 1u; w = psnr_put16(w, 0u);
    s_cb_opd = 0;
    deliver_reply(PSNR_ROOM_JOINED, rj, (u32)(w - rj));
    assert(s_cb_opd == 0x01C05555u && s_cb_args[2] == 0x0101u);
    u32 ev_key = (u32)s_cb_args[3];
    u32 out_ea = 0x72000u;
    assert(sceNpMatching2GetEventData(ctx, ev_key, out_ea, 4096u) > 0);
    u32 rdi = vm_read32(out_ea);
    assert(rdi != 0u);
    assert(vm_read32(rdi + 56) == 2u); /* roomGroupNum */
    u32 rg = vm_read32(rdi + 52);
    assert(rg != 0u && vm_read8(rg + 0) == 1u && vm_read32(rg + 12) == 5u);
    assert(vm_read8(rdi + 72) == 2u && vm_read8(rdi + 73) == 1u && vm_read16(rdi + 74) == 1u);
    u32 me = vm_read32(rdi + 44);
    assert(me != 0u && vm_read8(me + 58) == 2u); /* teamId */
    assert(vm_read32(me + 60) == rg);           /* roomGroup* -> group 1 */
    assert((vm_read32(me + 68) & 0x80000010u) == 0x80000010u);

    /* 2. JoinRoom preserves joinRoomGroupLabel (+12) and teamId (+44) */
    u32 jreq = 0x73000u;
    memset(vm_base + jreq, 0, 48);
    vm_write64(jreq + 0, 888ull);
    vm_write32(jreq + 12, jgl_ea);
    vm_write8(jreq + 44, 3u);
    s_mock_has_room_opts = 0;
    assert(sceNpMatching2JoinRoom(ctx, jreq, 0u, tid_ea) == CELL_OK);
    assert(s_mock_has_room_opts == 1 && s_mock_room_opts.team_id == 3u && s_mock_room_opts.has_join_group_label == 1);
    /* Deliver a truncated PSNR_ROOM_JOINED reply (OV-16a): must fail cleanly without OOB reads or leaking op. */
    {
        u8 bad_rj[24];
        memset(bad_rj, 0, sizeof(bad_rj));
        u8* bw = bad_rj;
        bw = psnr_put64(bw, 888ull);
        bw = psnr_put16(bw, 1u); bw = psnr_put16(bw, 1u);
        *bw++ = 10u; bw = psnr_put32(bw, 0u);
        bw = psnr_put16(bw, 0xFFFFu); /* claims 65535 bytes of ext attrs past end */
        s_cb_opd = 0;
        deliver_reply(PSNR_ROOM_JOINED, bad_rj, (u32)(bw - bad_rj));
        assert(s_cb_opd == 0x01C05555u && (s32)s_cb_args[4] < 0);
    }

    /* 3. SearchRoom forwards range/flags/intFilter/binFilter/attrId AND RPCN page 2 isn't double-skipped */
    s_mock_rpcn_ticket_mode = 1;
    u32 sreq = 0x74000u, ifl_ea = 0x74100u, bfl_ea = 0x74200u, bval_ea = 0x74240u, aids_ea = 0x74260u;
    memset(vm_base + sreq, 0, 56);
    vm_write32(sreq + 0, 1u);
    vm_write32(sreq + 4, 65537u);
    vm_write32(sreq + 16, 21u); /* startIndex = 21 (page 2!) */
    vm_write32(sreq + 20, 10u); /* max = 10 */
    vm_write32(sreq + 24, 0x00000003u);
    vm_write32(sreq + 28, 0x00000001u);
    memset(vm_base + ifl_ea, 0, 12);
    vm_write8(ifl_ea + 0, 1u);
    vm_write16(ifl_ea + 4, 0x4Cu);
    vm_write32(ifl_ea + 8, 7u);
    vm_write32(sreq + 32, ifl_ea);
    vm_write32(sreq + 36, 1u);
    memset(vm_base + bfl_ea, 0, 16);
    memcpy(vm_base + bval_ea, "CQ", 2);
    vm_write8(bfl_ea + 0, 1u);
    vm_write16(bfl_ea + 4, 0x54u);
    vm_write32(bfl_ea + 8, bval_ea);
    vm_write32(bfl_ea + 12, 2u);
    vm_write32(sreq + 40, bfl_ea);
    vm_write32(sreq + 44, 1u);
    vm_write16(aids_ea, 0x58u);
    vm_write32(sreq + 48, aids_ea);
    vm_write32(sreq + 52, 1u);

    s_mock_has_search_opts = 0;
    assert(sceNpMatching2SearchRoom(ctx, sreq, 0u, tid_ea) == CELL_OK);
    assert(s_mock_has_search_opts == 1);
    assert(s_mock_search_opts.start_index == 21u && s_mock_search_opts.max_results == 10u);
    assert(s_mock_search_opts.flag_filter == 3u && s_mock_search_opts.flag_attr == 1u);
    assert(s_mock_search_opts.int_filter_count == 1 && s_mock_search_opts.int_filters[0].id == 0x4Cu && s_mock_search_opts.int_filters[0].num == 7u);
    assert(s_mock_search_opts.bin_filter_count == 1 && s_mock_search_opts.bin_filters[0].id == 0x54u && s_mock_search_opts.bin_filters[0].len == 2u);
    assert(s_mock_search_opts.attr_id_count == 1 && s_mock_search_opts.attr_ids[0] == 0x58u);

    /* Deliver 1 matching room from RPCN page 2 (total=25, count=1) -> must list 1 room and total=25! */
    u8 slist[128];
    w = slist;
    w = psnr_put16(w, 25u); w = psnr_put16(w, 1u);
    w = psnr_put64(w, 999ull);
    memset(w, 0, 16); memcpy(w, "CQHost", 6); w += 16;
    *w++ = 1u; *w++ = 8u;
    w = psnr_put32(w, 1u); /* matches flagAttr */
    /* ext blob: int 0x4C=7 (7B) + bin 0x54="CQ" (7B) = 14B */
    w = psnr_put16(w, 14u);
    w = psnr_put16(w, 0x4Cu); *w++ = 0u; w = psnr_put32(w, 7u);
    w = psnr_put16(w, 0x54u); *w++ = 1u; w = psnr_put16(w, 2u); memcpy(w, "CQ", 2); w += 2;
    s_cb_opd = 0;
    deliver_reply(PSNR_ROOM_LIST, slist, (u32)(w - slist));
    assert(s_cb_opd == 0x01C05555u && s_cb_args[2] == 0x0106u);
    assert(sceNpMatching2GetEventData(ctx, (u32)s_cb_args[3], out_ea, 4096u) > 0);
    assert(vm_read32(out_ea + 0) == 21u && vm_read32(out_ea + 4) == 25u && vm_read32(out_ea + 8) == 1u);

    /* 4. PSNR_MEMBER_DATA push delivers ROOM_EV_UpdatedRoomMemberDataInternal (0x1107)
     * with >= 2 binary attributes using exact 24-byte SceNpMatching2RoomMemberBinAttrInternal stride! */
    u8 mp[96];
    w = mp;
    w = psnr_put64(w, 888ull);
    w = psnr_put16(w, 1u); /* member_id */
    *w++ = 4u;             /* new team_id */
    *w++ = 2u;             /* prev team_id */
    *w++ = 2u;             /* new group_id */
    w = psnr_put32(w, 0x00000020u);
    w = psnr_put32(w, 0x00000010u);
    /* bin attr 0x59 = "AB" (7B) + bin attr 0x5A = "XYZ" (8B) = 15B */
    w = psnr_put16(w, 15u);
    w = psnr_put16(w, 0x59u); *w++ = 1u; w = psnr_put16(w, 2u); memcpy(w, "AB", 2); w += 2;
    w = psnr_put16(w, 0x5Au); *w++ = 1u; w = psnr_put16(w, 3u); memcpy(w, "XYZ", 3); w += 3;
    s_cb_opd = 0;
    psnr_msg pmsg = { PSNR_MEMBER_DATA, 0u, mp, (u32)(w - mp) };
    s_mock_push_fn(&pmsg);
    assert(s_cb_opd == 0x01C06666u && s_cb_args[2] == 0x1107u);
    assert(sceNpMatching2GetEventData(ctx, (u32)s_cb_args[3], out_ea, 4096u) > 0);
    u32 new_m = vm_read32(out_ea + 0);
    u32 new_tid_ptr = vm_read32(out_ea + 12);
    u32 bin_ptr_tbl = vm_read32(out_ea + 16);
    assert(new_m != 0u && vm_read8(new_m + 58) == 4u);
    assert(new_tid_ptr != 0u && vm_read8(new_tid_ptr) == 4u);
    assert(vm_read32(out_ea + 20) == 2u); /* 2 updated bin attrs */
    assert(bin_ptr_tbl != 0u);
    u32 b0 = vm_read32(bin_ptr_tbl + 0);
    u32 b1 = vm_read32(bin_ptr_tbl + 4);
    assert(b0 != 0u && b1 == b0 + 24u); /* 24-byte SceNpMatching2RoomMemberBinAttrInternal stride */
    assert(vm_read16(b0 + 8) == 0x59u && vm_read32(b0 + 16) == 2u);
    assert(memcmp(vm_base + vm_read32(b0 + 12), "AB", 2) == 0);
    assert(vm_read16(b1 + 8) == 0x5Au && vm_read32(b1 + 16) == 3u);
    assert(memcmp(vm_base + vm_read32(b1 + 12), "XYZ", 3) == 0);

    assert(sceNpMatching2Term2() == CELL_OK);
    assert(sceNpTerm() == CELL_OK);
    s_mock_rpcn_ticket_mode = 0;
    s_mock_has_room_meta = 0;
    s_mock_has_member_meta = 0;
    printf("  [PASS] test_np_matching2_conquest_wire_fields\n");
}

int main(void)
{
    vm_base = (uint8_t*)calloc(1, 1u << 20);
    assert(vm_base != NULL);
    printf("Running Patch 0047 online/score/voice unit tests...\n");
    test_np_score();
    test_np_matching2_and_np();
    test_np_matching2_abi_and_signaling();
    test_np_matching2_multiroom_and_search();
    test_np_matching2_conquest_wire_fields();
    test_np_online_ticket();
    test_cell_voice_queues();
    free(vm_base);
    printf("ALL PATCH 0047 ONLINE/VOICE TESTS PASSED!\n");
    return 0;
}
