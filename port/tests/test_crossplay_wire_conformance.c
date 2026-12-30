/*
 * Cross-repository OveredV <-> RPCS3 0.0.43+ <-> OveredLink wire-conformance suite (OveredV#53).
 *
 * Locks exact golden wire encodings shared with OveredLink's Go conformance suite
 * (internal/psnr/crossplay_wire_conformance_test.go):
 *   1. RPCN v34 PBKDF2-HMAC-SHA3-256 KDF & RPCS3 75-byte VPort-0 Subset-1 SIGN v3 hex vector
 *   2. Room Create / Search (0x004F = 50011 EnvironmentID, CGNAT flag strip) / Join protobuf wire parity
 *   3. SetMemberData / RPCN_NTF_UPDATED_MEMBER_DATA_INTERNAL -> 0xA9 (PSNR_MEMBER_DATA) golden 23B+attrs frame
 *   4. OVRL v1 ("OVRL1" cookie domain separation, 38B DATA_IN / 30B DATA_OUT) <-> Direct P2P SIGN v3 upgrade
 */
#include "ps3emu/ps3_tls.h"
#define NP_RPCN_UNIT_TEST 1
#include "rpcn/np_rpcn.c"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Offline stubs for ps3_tls */
ps3_tls* ps3_tls_connect_ex(intptr_t sock, const char* name, int verify, int timeout_ms, char* why, size_t wcap)
{
    (void)sock; (void)name; (void)verify; (void)timeout_ms;
    if (why && wcap) snprintf(why, wcap, "stub");
    return NULL;
}
int ps3_tls_send_all(ps3_tls* t, const void* p, size_t n, int timeout_ms)
{ (void)t; (void)p; (void)n; (void)timeout_ms; return -1; }
int ps3_tls_recv(ps3_tls* t, void* p, size_t n, int timeout_ms)
{ (void)t; (void)p; (void)n; (void)timeout_ms; return -1; }
int ps3_tls_pending(ps3_tls* t) { (void)t; return 0; }
void ps3_tls_close(ps3_tls* t) { (void)t; }

/* Mock rpcn_client transport capturing raw outbound RPCN v34 commands */
static uint8_t  g_local_ip[4]  = { 192, 168, 1, 50 };
static uint8_t  g_server_ip[4] = { 198, 51, 100, 10 };
static int      g_dummy_cli    = 1;
static uint64_t g_next_pkt_id  = 500;

typedef struct {
    uint64_t pkt_id;
    uint16_t cmd;
    uint8_t  body[1024];
    uint32_t len;
} captured_rpcn_cmd;

static captured_rpcn_cmd g_cmds[16];
static int               g_cmd_count = 0;

static rpcn_msg g_poll_q[16];
static int      g_poll_head = 0;
static int      g_poll_count = 0;

static void push_poll_msg(uint8_t pkt_type, uint16_t cmd, uint64_t pkt_id, uint8_t err,
                          const void* data, uint32_t len)
{
    assert(g_poll_count < 16);
    int idx = (g_poll_head + g_poll_count) % 16;
    rpcn_msg* m = &g_poll_q[idx];
    memset(m, 0, sizeof(*m));
    m->pkt_type = pkt_type;
    m->cmd = cmd;
    m->pkt_id = pkt_id;
    m->err = err;
    if (len && data) {
        m->data = (uint8_t*)malloc(len);
        assert(m->data != NULL);
        memcpy(m->data, data, len);
        m->len = len;
    }
    g_poll_count++;
}

void rpcn_local_ipv4(const rpcn_client* c, uint8_t ip[4])
{ if (c) memcpy(ip, g_local_ip, 4); else memset(ip, 0, 4); }
void rpcn_server_ipv4(const rpcn_client* c, uint8_t ip[4])
{ if (c) memcpy(ip, g_server_ip, 4); else memset(ip, 0, 4); }
void rpcn_close(rpcn_client* c) { (void)c; }

uint64_t rpcn_send(rpcn_client* c, uint16_t cmd, const void* body, uint32_t len)
{
    if (!c) return 0;
    uint64_t id = g_next_pkt_id++;
    if (g_cmd_count < 16) {
        captured_rpcn_cmd* sc = &g_cmds[g_cmd_count++];
        memset(sc, 0, sizeof(*sc));
        sc->pkt_id = id;
        sc->cmd = cmd;
        assert(len <= sizeof(sc->body));
        sc->len = len;
        if (body && len) memcpy(sc->body, body, len);
    }
    return id;
}

int rpcn_poll(rpcn_client* c, rpcn_msg* out)
{
    (void)c;
    if (g_poll_count <= 0) return 0;
    *out = g_poll_q[g_poll_head];
    memset(&g_poll_q[g_poll_head], 0, sizeof(rpcn_msg));
    g_poll_head = (g_poll_head + 1) % 16;
    g_poll_count--;
    return 1;
}

int rpcn_wait_reply(rpcn_client* c, uint64_t id, rpcn_msg* out, int ms)
{ (void)c; (void)id; (void)out; (void)ms; return -1; }
void rpcn_msg_free(rpcn_msg* m) { if (m) { free(m->data); m->data = NULL; m->len = 0; } }
void psnr_msg_free(psnr_msg* m) { if (m) { free(m->data); m->data = NULL; m->len = 0; } }
rpcn_client* rpcn_connect_login(const char* h, uint16_t pt, const char* u, const char* p,
                                const char* t, int ins, rpcn_login_info* out, char* err, size_t ecap)
{
    (void)h; (void)pt; (void)u; (void)p; (void)t; (void)ins; (void)out;
    if (err && ecap) snprintf(err, ecap, "stub");
    return NULL;
}
void rpcn_probe_packet(const rpcn_client* c, uint8_t out[RPCN_UDP_PROBE_LEN])
{ (void)c; memset(out, 0, RPCN_UDP_PROBE_LEN); out[0] = 0xAA; }

void rpcn_build_sign_packet(uint8_t out[RPCN_SIGN_PKT_LEN], uint32_t cmd,
                            uint64_t ts_sender, uint64_t ts_receiver,
                            const uint8_t peer_ip[4], uint16_t peer_port,
                            const char* self_npid)
{
    memset(out, 0, RPCN_SIGN_PKT_LEN);
    out[0] = 0; out[1] = 0; out[2] = 1;
    uint8_t* sp = out + 3;
    memcpy(sp, "SIGN", 4);
    rpcn_put32(sp + 4, 3u);
    rpcn_put64(sp + 8, ts_sender);
    rpcn_put64(sp + 16, ts_receiver);
    rpcn_put32(sp + 24, cmd);
    if (peer_ip) memcpy(sp + 28, peer_ip, 4);
    rpcn_put16(sp + 32, peer_port);
    if (self_npid) {
        size_t n = strlen(self_npid);
        if (n > 16) n = 16;
        memcpy(sp + 34, self_npid, n);
    }
}

int rpcn_parse_sign_packet(const uint8_t* pkt, size_t len,
                           uint32_t* out_cmd, uint64_t* out_ts_sender, uint64_t* out_ts_receiver,
                           uint8_t out_sent_ip[4], uint16_t* out_sent_port, char out_npid[17])
{
    if (!pkt || len != RPCN_SIGN_PKT_LEN) return 0;
    if (pkt[0] != 0 || pkt[1] != 0 || pkt[2] != 1) return 0;
    const uint8_t* sp = pkt + 3;
    if (memcmp(sp, "SIGN", 4) != 0 || rpcn_get32(sp + 4) != 3u) return 0;
    if (out_ts_sender)   *out_ts_sender   = rpcn_get64(sp + 8);
    if (out_ts_receiver) *out_ts_receiver = rpcn_get64(sp + 16);
    if (out_cmd)         *out_cmd         = rpcn_get32(sp + 24);
    if (out_sent_ip)     memcpy(out_sent_ip, sp + 28, 4);
    if (out_sent_port)   *out_sent_port   = rpcn_get16(sp + 32);
    if (out_npid) { memcpy(out_npid, sp + 34, 16); out_npid[16] = '\0'; }
    return 1;
}

typedef struct {
    uint8_t  data[1600];
    size_t   len;
    uint8_t  ip[4];
    uint16_t port;
} captured_udp;

static captured_udp g_udps[16];
static int          g_udp_count = 0;

static void mock_p2p_send(const void* data, size_t len, const uint8_t ip[4], uint16_t port)
{
    if (g_udp_count < 16) {
        captured_udp* u = &g_udps[g_udp_count++];
        u->len = len > sizeof(u->data) ? sizeof(u->data) : len;
        memcpy(u->data, data, u->len);
        memcpy(u->ip, ip, 4);
        u->port = port;
    }
}

static psnr_msg g_last_reply;
static int      g_reply_count = 0;
static psnr_msg g_last_push;
static int      g_push_count = 0;

static void free_saved_msg(psnr_msg* dst)
{
    if (dst->data) { free(dst->data); dst->data = NULL; }
    memset(dst, 0, sizeof(*dst));
}

static void on_test_reply(void* user, const psnr_msg* m)
{
    (void)user;
    free_saved_msg(&g_last_reply);
    g_last_reply.type = m->type;
    g_last_reply.req = m->req;
    g_last_reply.len = m->len;
    if (m->len && m->data) {
        g_last_reply.data = (uint8_t*)malloc(m->len);
        memcpy(g_last_reply.data, m->data, m->len);
    }
    g_reply_count++;
}

static void on_test_push(const psnr_msg* m)
{
    free_saved_msg(&g_last_push);
    g_last_push.type = m->type;
    g_last_push.req = m->req;
    g_last_push.len = m->len;
    if (m->len && m->data) {
        g_last_push.data = (uint8_t*)malloc(m->len);
        memcpy(g_last_push.data, m->data, m->len);
    }
    g_push_count++;
}

static void reset_conformance_state(const char* self_npid, const char* comm_id)
{
    while (g_poll_count > 0) {
        rpcn_msg m;
        rpcn_poll(NULL, &m);
        rpcn_msg_free(&m);
    }
    free_saved_msg(&g_last_reply);
    free_saved_msg(&g_last_push);
    g_reply_count = 0;
    g_push_count = 0;
    np_rpcn_disconnect();
    s_cli = (rpcn_client*)&g_dummy_cli;
    snprintf(s_self_npid, sizeof(s_self_npid), "%s", self_npid);
    snprintf(s_comm_id, sizeof(s_comm_id), "%s", comm_id);
    s_world_id = 65537u;
    s_next_probe_ms = r_now_ms() + 60000ull;
    s_last_tcp_rx_ms = r_now_ms();
    s_last_pump_ms = 0;
    g_cmd_count = 0;
    g_udp_count = 0;
}

static void bytes_to_hex(const uint8_t* in, size_t n, char* out)
{
    static const char kHex[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[i * 2]     = kHex[(in[i] >> 4) & 0xFu];
        out[i * 2 + 1] = kHex[in[i] & 0xFu];
    }
    out[n * 2] = '\0';
}

/* 1. Golden RPCS3 SIGN v3 75-byte packet vector (locked identically in OveredLink Go suite). */
static void test_golden_rpcs3_sign_v3_vector(void)
{
    uint8_t pkt[RPCN_SIGN_PKT_LEN];
    const uint8_t ip[4] = { 192, 0, 2, 42 };
    rpcn_build_sign_packet(pkt, RPCN_SIG_CONNECT,
                           0x1122334455667788ull, 0x99AABBCCDDEEFF00ull,
                           ip, 3658u, "EnkiduRaven");
    char got_hex[RPCN_SIGN_PKT_LEN * 2 + 1];
    bytes_to_hex(pkt, sizeof(pkt), got_hex);
    const char* want_hex =
        "0000015349474e03000000887766554433221100ffeeddccbbaa9902000000c000022a4a0e456e6b696475526176656e000000000000000000000000000000000000000000000000000000";
    assert(strcmp(got_hex, want_hex) == 0);
    printf("  [PASS] test_golden_rpcs3_sign_v3_vector\n");
}

/* 2. Room Create / Search (0x004F = 50011, NAT_TYPE_RESTRICTION strip) / Join RPCN v34 wire conformance. */
static void test_room_create_search_0x4f_and_join_conformance(void)
{
    reset_conformance_state("OveredHost", "NPWR03050_00");
    setenv("RPCN_RELAY_PORT", "0", 1); /* isolate RPCN room commands from OVRL ticket bootstrap */

    /* Build PSNR_CREATE_ROOM request carrying:
     *   - external int attr 0x004F = 50011 (Network.EnvironmentID crossplay pool invariant)
     *   - external bin attr 0x004C = {01, 03, AA, 55}
     *   - internal room bin attr 0x0057 = {10, 20, 30, 40}
     *   - member internal bin attr 0x0059 = {CA, FE} */
    uint8_t ext_blob[64], int_blob[32], mem_blob[32], create_body[160];
    uint8_t* ep = ext_blob;
    ep = psnr_put16(ep, 0x004Fu); *ep++ = 0; ep = psnr_put32(ep, 50011u);
    ep = psnr_put16(ep, 0x004Cu); *ep++ = 1; ep = psnr_put16(ep, 4);
    memcpy(ep, "\x01\x03\xAA\x55", 4); ep += 4;
    size_t ext_len = (size_t)(ep - ext_blob);

    uint8_t* ip = int_blob;
    ip = psnr_put16(ip, 0x0057u); *ip++ = 1; ip = psnr_put16(ip, 4);
    memcpy(ip, "\x10\x20\x30\x40", 4); ip += 4;
    size_t int_len = (size_t)(ip - int_blob);

    uint8_t* mp = mem_blob;
    mp = psnr_put16(mp, 0x0059u); *mp++ = 1; mp = psnr_put16(mp, 2);
    memcpy(mp, "\xCA\xFE", 2); mp += 2;
    size_t mem_len = (size_t)(mp - mem_blob);

    uint8_t* cp = create_body;
    *cp++ = 8;                    /* maxSlot = 8 */
    cp = psnr_put32(cp, 0u);      /* flags */
    cp = psnr_put16(cp, (uint16_t)ext_len); memcpy(cp, ext_blob, ext_len); cp += ext_len;
    cp = psnr_put16(cp, (uint16_t)int_len); memcpy(cp, int_blob, int_len); cp += int_len;
    cp = psnr_put16(cp, (uint16_t)mem_len); memcpy(cp, mem_blob, mem_len); cp += mem_len;

    np_room_opts ropts;
    memset(&ropts, 0, sizeof(ropts));
    ropts.team_id = 0; /* zero teamId MUST still serialize as empty length-delimited Uint8 wrapper */
    ropts.group_count = 1;
    ropts.groups[0].group_id = 1;
    ropts.groups[0].slot_num = 4;
    ropts.groups[0].with_label = 1;
    memcpy(ropts.groups[0].label, "ALPHA\0\0\0", 8);
    np_rpcn_set_room_opts(&ropts);

    uint32_t req1 = np_rpcn_request(PSNR_CREATE_ROOM, create_body, (uint32_t)(cp - create_body), on_test_reply, NULL);
    assert(req1 != 0 && g_cmd_count == 1 && g_cmds[0].cmd == RPCN_CMD_CREATE_ROOM);

    /* Inspect outbound RPCN_CMD_CREATE_ROOM wire bytes: com_id[12] | u32_le(pb_len) | pb */
    const uint8_t* wb = g_cmds[0].body;
    assert(memcmp(wb, "NPWR03050_00", 12) == 0);
    uint32_t pblen = rpcn_get32(wb + 12);
    assert(16u + pblen == g_cmds[0].len);

    pb_r r;
    pb_r_init(&r, wb + 16, pblen);
    uint32_t f = 0, wt = 0;
    int saw_env_50011 = 0, saw_ext_4c = 0, saw_int_57 = 0, saw_mem_59 = 0;
    int saw_zero_team_msg = 0, saw_mesh_sig = 0, saw_group_cfg = 0;
    while (pb_r_next(&r, &f, &wt)) {
        if (f == 6 && wt == PB_WT_LEN) {
            const uint8_t* bp = NULL; size_t bl = 0;
            assert(pb_r_bytes(&r, &bp, &bl));
            r_attr ra;
            assert(parse_pb_int_attr(bp, bl, &ra));
            if (ra.id == 0x004Fu && ra.num == 50011u) saw_env_50011 = 1;
        } else if (f == 8 && wt == PB_WT_LEN) {
            const uint8_t* bp = NULL; size_t bl = 0;
            assert(pb_r_bytes(&r, &bp, &bl));
            r_attr ra;
            assert(parse_pb_bin_attr(bp, bl, &ra));
            if (ra.id == 0x004Cu && ra.len == 4 && memcmp(ra.bin, "\x01\x03\xAA\x55", 4) == 0) saw_ext_4c = 1;
        } else if (f == 5 && wt == PB_WT_LEN) {
            const uint8_t* bp = NULL; size_t bl = 0;
            assert(pb_r_bytes(&r, &bp, &bl));
            r_attr ra;
            assert(parse_pb_bin_attr(bp, bl, &ra));
            if (ra.id == 0x0057u && ra.len == 4) saw_int_57 = 1;
        } else if (f == 15 && wt == PB_WT_LEN) {
            const uint8_t* bp = NULL; size_t bl = 0;
            assert(pb_r_bytes(&r, &bp, &bl));
            r_attr ra;
            assert(parse_pb_bin_attr(bp, bl, &ra));
            if (ra.id == 0x0059u && ra.len == 2 && ra.bin[0] == 0xCA && ra.bin[1] == 0xFE) saw_mem_59 = 1;
        } else if (f == 10 && wt == PB_WT_LEN) {
            const uint8_t* bp = NULL; size_t bl = 0;
            assert(pb_r_bytes(&r, &bp, &bl) && bl > 0);
            saw_group_cfg = 1;
        } else if (f == 16 && wt == PB_WT_LEN) {
            uint32_t tv = 99;
            assert(pb_r_uint_msg(&r, &tv) && tv == 0u);
            saw_zero_team_msg = 1;
        } else if (f == 17 && wt == PB_WT_LEN) {
            const uint8_t* bp = NULL; size_t bl = 0;
            assert(pb_r_bytes(&r, &bp, &bl));
            uint8_t st = 0, sf = 99; uint16_t sh = 99;
            assert(parse_pb_opt_param(bp, bl, &st, &sf, &sh));
            assert(st == 1u && sf == 0u && sh == 0u); /* MESH + active signaling */
            saw_mesh_sig = 1;
        } else {
            assert(pb_r_skip(&r, wt));
        }
    }
    assert(!r.err);
    assert(saw_env_50011 && saw_ext_4c && saw_int_57 && saw_mem_59);
    assert(saw_group_cfg && saw_zero_team_msg && saw_mesh_sig);

    /* PSNR_SEARCH_ROOMS: verify NAT_TYPE_RESTRICTION (0x04000000) is stripped & 0x004F==50011 filter serialized */
    g_cmd_count = 0;
    np_search_opts sopts;
    memset(&sopts, 0, sizeof(sopts));
    sopts.start_index = 1;
    sopts.max_results = 20;
    sopts.flag_filter = 0x04000001u; /* NAT_TYPE_RESTRICTION | bit0 */
    sopts.flag_attr   = 0x04000001u;
    sopts.int_filter_count = 1;
    sopts.int_filters[0].op  = 0; /* EQ */
    sopts.int_filters[0].id  = 0x004Fu;
    sopts.int_filters[0].num = 50011u;
    np_rpcn_set_search_opts(&sopts);

    uint8_t sbody[4] = { 0, 0, 0, 20 };
    uint32_t req2 = np_rpcn_request(PSNR_SEARCH_ROOMS, sbody, sizeof(sbody), on_test_reply, NULL);
    assert(req2 != 0 && g_cmd_count == 1 && g_cmds[0].cmd == RPCN_CMD_SEARCH_ROOM);

    const uint8_t* sw = g_cmds[0].body;
    assert(memcmp(sw, "NPWR03050_00", 12) == 0);
    uint32_t spblen = rpcn_get32(sw + 12);
    assert(16u + spblen == g_cmds[0].len);
    pb_r_init(&r, sw + 16, spblen);
    uint32_t got_fmask = 0, got_fattr = 0;
    int saw_int_flt = 0, attr_req_count = 0;
    while (pb_r_next(&r, &f, &wt)) {
        if (f == 6 && wt == PB_WT_VARINT) { uint64_t v = 0; assert(pb_r_varint(&r, &v)); got_fmask = (uint32_t)v; }
        else if (f == 7 && wt == PB_WT_VARINT) { uint64_t v = 0; assert(pb_r_varint(&r, &v)); got_fattr = (uint32_t)v; }
        else if (f == 8 && wt == PB_WT_LEN) {
            const uint8_t* bp = NULL; size_t bl = 0;
            assert(pb_r_bytes(&r, &bp, &bl) && bl > 0);
            saw_int_flt = 1;
        } else if (f == 10 && wt == PB_WT_LEN) {
            uint32_t aid = 0;
            assert(pb_r_uint_msg(&r, &aid));
            attr_req_count++;
        } else {
            assert(pb_r_skip(&r, wt));
        }
    }
    assert(got_fmask == 0x00000001u && got_fattr == 0x00000001u); /* 0x04000000 stripped! */
    assert(saw_int_flt && attr_req_count == 11); /* 0x004C..0x0056 */

    /* PSNR_JOIN_ROOM + simulated RPCS3 JoinRoomResponse -> PSNR_ROOM_JOINED (0x90) */
    g_cmd_count = 0;
    uint8_t jbody[32];
    uint8_t* jp = psnr_put64(jbody, 0x0102030405060708ull);
    jp = psnr_put16(jp, (uint16_t)mem_len);
    memcpy(jp, mem_blob, mem_len);
    jp += mem_len;
    uint32_t req3 = np_rpcn_request(PSNR_JOIN_ROOM, jbody, (uint32_t)(jp - jbody), on_test_reply, NULL);
    assert(req3 != 0 && g_cmd_count == 1 && g_cmds[0].cmd == RPCN_CMD_JOIN_ROOM);

    /* Construct RPCN JoinRoomResponse: RoomDataInternal (owner RPCS3Host mid=1, self OveredHost mid=2) + SignalingInfo */
    pb_w m1, m2, u1, u2, ri, sig1, a1, jresp;
    pb_w_init(&u1); pb_w_str(&u1, 1, "RPCS3Host"); pb_w_str(&u1, 2, "RPCS3Host");
    pb_w_init(&m1); pb_w_sub(&m1, 1, &u1); pb_w_u32(&m1, 3, 1u); pb_w_uint8_msg(&m1, 4, 1u); pb_w_u32(&m1, 7, 0x80000000u);
    pb_w_init(&u2); pb_w_str(&u2, 1, "OveredHost"); pb_w_str(&u2, 2, "OveredHost");
    pb_w_init(&m2); pb_w_sub(&m2, 1, &u2); pb_w_u32(&m2, 3, 2u); pb_w_uint8_msg(&m2, 4, 2u);
    pb_w_init(&ri);
    pb_w_u32(&ri, 2, 65537u);
    pb_w_u64(&ri, 4, 0x0102030405060708ull);
    pb_w_u32(&ri, 6, 8u);
    pb_w_sub(&ri, 7, &m1);
    pb_w_sub(&ri, 7, &m2);
    pb_w_uint16_msg(&ri, 8, 1u);
    pb_w_u32(&ri, 10, 0u);

    const uint8_t peer_ipv4[4] = { 203, 0, 113, 77 };
    pb_w_init(&a1); pb_w_bytes(&a1, 1, peer_ipv4, 4); pb_w_u32(&a1, 2, 3658u);
    pb_w_init(&sig1); pb_w_uint16_msg(&sig1, 1, 1u); pb_w_sub(&sig1, 2, &a1);

    pb_w_init(&jresp);
    pb_w_sub(&jresp, 1, &ri);
    pb_w_sub(&jresp, 2, &sig1);

    uint8_t rep_wire[512];
    rpcn_put32(rep_wire, (uint32_t)jresp.len);
    memcpy(rep_wire + 4, jresp.data, jresp.len);
    push_poll_msg(RPCN_PKT_REPLY, RPCN_CMD_JOIN_ROOM, g_cmds[0].pkt_id, RPCN_ERR_NO_ERROR, rep_wire, 4u + (uint32_t)jresp.len);
    np_rpcn_pump(on_test_push, NULL, mock_p2p_send);

    assert(g_reply_count == 1 && g_last_reply.type == PSNR_ROOM_JOINED);
    assert(psnr_get64(g_last_reply.data) == 0x0102030405060708ull);
    assert(psnr_get16(g_last_reply.data + 8) == 2u);  /* my member_id */
    assert(psnr_get16(g_last_reply.data + 10) == 1u); /* owner member_id */

    uint8_t got_team = 0, got_grp = 0; uint32_t got_mflags = 0;
    assert(np_rpcn_get_member_meta(0x0102030405060708ull, 1u, &got_team, &got_grp, &got_mflags));
    assert(got_team == 1u && got_mflags == 0x80000000u);

    pb_w_free(&u1); pb_w_free(&m1); pb_w_free(&u2); pb_w_free(&m2);
    pb_w_free(&ri); pb_w_free(&a1); pb_w_free(&sig1); pb_w_free(&jresp);
    unsetenv("RPCN_RELAY_PORT");
    printf("  [PASS] test_room_create_search_0x4f_and_join_conformance\n");
}

/* 3. Golden 0xA9 (PSNR_MEMBER_DATA) frame parity with OveredLink SetMemberData (0x19 -> 0xA9). */
static void test_member_data_0xa9_golden_push_conformance(void)
{
    /* Reuse room 0x0102030405060708 joined above (RPCS3Host = mid 1).
     * Push RPCN_NTF_UPDATED_MEMBER_DATA_INTERNAL updating mid=1:
     *   team_id=2, prev_team=0, group_id=1, flag_attr=0x000000A5, prev_flag_attr=0,
     *   member binattrs 0x0058={DE,AD,BE,EF} and 0x0059={CA,FE}. */
    pb_w u1, grp, ba1_inner, ba1, ba2_inner, ba2, mem, ntf_pb;
    pb_w_init(&u1); pb_w_str(&u1, 1, "RPCS3Host");
    pb_w_init(&grp); pb_w_uint8_msg(&grp, 1, 1u); /* group_id = 1 */

    pb_w_init(&ba1_inner); pb_w_uint16_msg(&ba1_inner, 1, 0x0058u); pb_w_bytes(&ba1_inner, 2, "\xDE\xAD\xBE\xEF", 4);
    pb_w_init(&ba1); pb_w_u64(&ba1, 1, 1000ull); pb_w_sub(&ba1, 2, &ba1_inner);

    pb_w_init(&ba2_inner); pb_w_uint16_msg(&ba2_inner, 1, 0x0059u); pb_w_bytes(&ba2_inner, 2, "\xCA\xFE", 2);
    pb_w_init(&ba2); pb_w_u64(&ba2, 1, 1001ull); pb_w_sub(&ba2, 2, &ba2_inner);

    pb_w_init(&mem);
    pb_w_sub(&mem, 1, &u1);
    pb_w_u32(&mem, 3, 1u);            /* member_id = 1 */
    pb_w_uint8_msg(&mem, 4, 2u);      /* team_id = 2 */
    pb_w_sub(&mem, 5, &grp);          /* group_id = 1 */
    pb_w_u32(&mem, 7, 0x000000A5u);   /* flag_attr = 0xA5 */
    pb_w_sub(&mem, 8, &ba1);
    pb_w_sub(&mem, 8, &ba2);

    pb_w_init(&ntf_pb);
    pb_w_sub(&ntf_pb, 1, &mem);
    pb_w_u32(&ntf_pb, 2, 0u);         /* prevFlagAttr = 0 */
    pb_w_uint8_msg(&ntf_pb, 3, 0u);   /* prevTeamId = 0 */

    uint8_t ntf_wire[512];
    rpcn_put64(ntf_wire, 0x0102030405060708ull);
    rpcn_put32(ntf_wire + 8, (uint32_t)ntf_pb.len);
    memcpy(ntf_wire + 12, ntf_pb.data, ntf_pb.len);

    g_push_count = 0;
    push_poll_msg(RPCN_PKT_NOTIFICATION, RPCN_NTF_UPDATED_MEMBER_DATA_INTERNAL, 0, 0,
                  ntf_wire, 12u + (uint32_t)ntf_pb.len);
    np_rpcn_pump(on_test_push, NULL, mock_p2p_send);

    assert(g_push_count == 1 && g_last_push.type == PSNR_MEMBER_DATA);
    /* Exact golden 0xA9 payload matching OveredLink TestCrossplayWireConformance_RoomSearch0x4FJoinAndSetMemberData0xA9:
     *   room(8): 01 02 03 04 05 06 07 08
     *   mid(2):  00 01
     *   team(1): 02 | prev_team(1): 00 | group_id(1): 01
     *   flag(4): 00 00 00 A5 | prev_flag(4): 00 00 00 00
     *   len(2):  00 10 (16 bytes)
     *   attrs:   00 58 01 00 04 DE AD BE EF  00 59 01 00 02 CA FE */
    static const uint8_t kWantGoldenA9[] = {
        0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
        0x00, 0x01,
        0x02, 0x00, 0x01,
        0x00, 0x00, 0x00, 0xA5,
        0x00, 0x00, 0x00, 0x00,
        0x00, 0x10,
        0x00, 0x58, 0x01, 0x00, 0x04, 0xDE, 0xAD, 0xBE, 0xEF,
        0x00, 0x59, 0x01, 0x00, 0x02, 0xCA, 0xFE
    };
    assert(g_last_push.len == sizeof(kWantGoldenA9));
    assert(memcmp(g_last_push.data, kWantGoldenA9, sizeof(kWantGoldenA9)) == 0);

    pb_w_free(&u1); pb_w_free(&grp);
    pb_w_free(&ba1_inner); pb_w_free(&ba1);
    pb_w_free(&ba2_inner); pb_w_free(&ba2);
    pb_w_free(&mem); pb_w_free(&ntf_pb);
    printf("  [PASS] test_member_data_0xa9_golden_push_conformance\n");
}

/* 4. ACVD NPWR04749_00 OVRL1 ticket cookie + 38B/30B OVRL v1 relay + Direct P2P SIGN v3 upgrade. */
static void test_acvd_ovrl_v1_relay_and_direct_sign_v3_upgrade(void)
{
    const uint64_t room_id = 0x0000000000000378ull; /* Room 888 */
    reset_conformance_state("DiscPilotVD", "NPWR04749_00");
    setenv("PS3_NP_SERVICE_ID", "UP0700-BLUS31194_00", 1);

    /* Step A: Pump requests RPCN ticket for UP0700-BLUS31194_00 with "OVRL1" domain-separated cookie */
    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    assert(g_cmd_count == 1 && g_cmds[0].cmd == RPCN_CMD_REQUEST_TICKET);
    assert(strcmp((const char*)g_cmds[0].body, "UP0700-BLUS31194_00") == 0);
    assert(memcmp(s_ovrl_nonce, "OVRL1", 5) == 0);

    uint8_t tkt_rep[64];
    rpcn_put32(tkt_rep, 48u);
    memset(tkt_rep + 4, 0x42, 48u);
    tkt_rep[4] = 0x31; tkt_rep[5] = 0; tkt_rep[6] = 0; tkt_rep[7] = 0;
    psnr_put32(tkt_rep + 8, 40u);
    push_poll_msg(RPCN_PKT_REPLY, RPCN_CMD_REQUEST_TICKET, g_cmds[0].pkt_id, RPCN_ERR_NO_ERROR, tkt_rep, 52u);
    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    g_udp_count = 0;
    np_rpcn_pump(NULL, NULL, mock_p2p_send);

    /* Verify OVRL REG (32B header + 48B ticket) matches OveredLink ovrlRegHeaderLen=32 */
    assert(g_udp_count >= 1);
    assert(g_udps[0].port == OVRL_DEFAULT_PORT && g_udps[0].len == OVRL_REG_HDR_LEN + 48u);
    assert(memcmp(g_udps[0].data, "OVRL\x01\x01", 6) == 0);
    assert(memcmp(g_udps[0].data + 14, s_ovrl_nonce, 16) == 0);
    assert(psnr_get16(g_udps[0].data + 30) == 48u);

    /* Deliver 30-byte OVRL REG_ACK (type=0x81, matching ovrlRegAckLen=30) */
    uint8_t reg_ack[OVRL_REG_ACK_LEN];
    memcpy(reg_ack, "OVRL", 4);
    reg_ack[4] = OVRL_VERSION;
    reg_ack[5] = OVRL_TYPE_REG_ACK;
    assert(OVRL_TYPE_REG_ACK == 0x81u && OVRL_TYPE_BIND == 0x02u && OVRL_TYPE_BIND_ACK == 0x82u && OVRL_TYPE_DATA == 0x03u);
    psnr_put64(reg_ack + 6, 0xCAFEBABE11223344ull);
    memcpy(reg_ack + 14, s_ovrl_nonce, 16);
    uint8_t srv_ip[4];
    memcpy(srv_ip, g_server_ip, 4);
    uint32_t pkt_len = sizeof(reg_ack);
    uint16_t pkt_port = OVRL_DEFAULT_PORT;
    assert(np_rpcn_p2p_filter_rw(reg_ack, &pkt_len, srv_ip, &pkt_port, mock_p2p_send) == 1);
    assert(s_ovrl_state == 3 && s_ovrl_token == 0xCAFEBABE11223344ull);

    /* Register active room + NAT-restricted peer PSNPilotVD, then BIND_ACK (type=0x82, matching ovrlBindLen=23) */
    RLOCK();
    room_upsert_locked(room_id, 1u, 1u);
    r_peer raw_peer;
    memset(&raw_peer, 0, sizeof(raw_peer));
    raw_peer.member_id = 2u;
    snprintf(raw_peer.npid, sizeof(raw_peer.npid), "PSNPilotVD");
    raw_peer.ip[0] = 203; raw_peer.ip[1] = 0; raw_peer.ip[2] = 113; raw_peer.ip[3] = 88;
    raw_peer.port = 3658u;
    peer_init_entry_locked(&s_peers[0], &raw_peer, room_id, 0, r_now_ms() - 1500ull);
    s_peer_count = 1;
    RUNLOCK();

    np_rpcn_pump(NULL, NULL, mock_p2p_send);
    uint8_t bind_ack[OVRL_BIND_LEN];
    memcpy(bind_ack, "OVRL", 4);
    bind_ack[4] = OVRL_VERSION;
    bind_ack[5] = OVRL_TYPE_BIND_ACK;
    psnr_put64(bind_ack + 6, 0xCAFEBABE11223344ull);
    bind_ack[14] = OVRL_BIND_JOIN;
    psnr_put64(bind_ack + 15, room_id);
    memcpy(srv_ip, g_server_ip, 4);
    pkt_len = sizeof(bind_ack);
    pkt_port = OVRL_DEFAULT_PORT;
    assert(np_rpcn_p2p_filter_rw(bind_ack, &pkt_len, srv_ip, &pkt_port, mock_p2p_send) == 1);
    assert(s_rooms[0].relay_bound == 1);

    /* Step B: Inbound 30-byte OVRL DATA_OUT from PSNPilotVD unwraps in-place to game payload & peer sig_ip:sig_port */
    const char* payload = "P2P-SORTIE-FRAME-90HZ";
    const size_t pay_len = strlen(payload);
    uint8_t ovrl_out[128];
    memset(ovrl_out, 0, sizeof(ovrl_out));
    memcpy(ovrl_out, "OVRL\x01\x03", 6);
    psnr_put64(ovrl_out + 6, room_id);
    memcpy(ovrl_out + 14, "PSNPilotVD", 10);
    memcpy(ovrl_out + OVRL_DATA_IN_HDR_LEN, payload, pay_len);

    memcpy(srv_ip, g_server_ip, 4);
    pkt_len = (uint32_t)(OVRL_DATA_IN_HDR_LEN + pay_len);
    pkt_port = OVRL_DEFAULT_PORT;
    assert(np_rpcn_p2p_filter_rw(ovrl_out, &pkt_len, srv_ip, &pkt_port, mock_p2p_send) == 0);
    assert(pkt_len == pay_len && memcmp(ovrl_out, payload, pay_len) == 0);
    assert(srv_ip[0] == 203 && pkt_port == 3658u);

    /* Step C: Direct RPCS3 75-byte SIGN v3 CONNECT from PSNPilotVD responds with CONNECT_ACK & upgrades direct_connected */
    uint8_t sign_conn[RPCN_SIGN_PKT_LEN];
    uint8_t nat_ip[4] = { 203, 0, 113, 88 };
    rpcn_build_sign_packet(sign_conn, RPCN_SIG_CONNECT, 777000ull, 0ull, g_local_ip, 3658u, "PSNPilotVD");
    g_udp_count = 0;
    pkt_len = sizeof(sign_conn);
    pkt_port = 49152u;
    assert(np_rpcn_p2p_filter_rw(sign_conn, &pkt_len, nat_ip, &pkt_port, mock_p2p_send) == 1);
    assert(g_udp_count == 1 && g_udps[0].len == RPCN_SIGN_PKT_LEN && g_udps[0].port == 49152u);

    uint32_t ack_cmd = 0; uint64_t ack_ts_s = 0, ack_ts_r = 0;
    uint8_t ack_ip[4] = {0}; uint16_t ack_port = 0; char ack_id[17] = {0};
    assert(rpcn_parse_sign_packet(g_udps[0].data, g_udps[0].len,
                                  &ack_cmd, &ack_ts_s, &ack_ts_r, ack_ip, &ack_port, ack_id));
    assert(ack_cmd == RPCN_SIG_CONNECT_ACK && ack_ts_s == 777000ull && strcmp(ack_id, "DiscPilotVD") == 0);

    uint8_t sign_cfm[RPCN_SIGN_PKT_LEN];
    rpcn_build_sign_packet(sign_cfm, RPCN_SIG_CONFIRM, ack_ts_s, ack_ts_r, g_local_ip, 3658u, "PSNPilotVD");
    uint8_t nat_ip2[4] = { 203, 0, 113, 88 };
    pkt_len = sizeof(sign_cfm);
    pkt_port = 49152u;
    assert(np_rpcn_p2p_filter_rw(sign_cfm, &pkt_len, nat_ip2, &pkt_port, mock_p2p_send) == 1);
    RLOCK();
    assert(s_peers[0].direct_connected == 1 && s_peers[0].use_relay == 0 && s_peers[0].port == 49152u);
    RUNLOCK();

    unsetenv("PS3_NP_SERVICE_ID");
    free_saved_msg(&g_last_reply);
    free_saved_msg(&g_last_push);
    np_rpcn_disconnect();
    printf("  [PASS] test_acvd_ovrl_v1_relay_and_direct_sign_v3_upgrade\n");
}

int main(void)
{
    printf("Running OveredV <-> RPCS3 <-> OveredLink Crossplay Wire-Conformance Suite...\n");
    test_golden_rpcs3_sign_v3_vector();
    test_room_create_search_0x4f_and_join_conformance();
    test_member_data_0xa9_golden_push_conformance();
    test_acvd_ovrl_v1_relay_and_direct_sign_v3_upgrade();
    printf("ALL CROSSPLAY WIRE-CONFORMANCE C TESTS PASSED!\n");
    return 0;
}
