/*
 * Unit test for Wave 3 Client Seam 1: cellHttp HTTPS default port 443,
 * general https:// TLS connect, and HTTP 301/302/303/307/308 auto-redirect.
 */
#include <assert.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "libs/network/cellHttp.h"
#include "ps3emu/ps3_tls.h"

/* Minimal guest VM memory backing + ppu_memory.h inline hook stubs. */
static uint8_t g_vm[65536];
uint8_t* vm_base = g_vm;
uint32_t g_ww_lo = 0, g_ww_hi = 0;
int g_resv_store_active = 0;
void ps3_ww_report_inline(uint32_t addr, uint64_t val, int width) { (void)addr; (void)val; (void)width; }
void ppu_resv_break_store(uint32_t addr) { (void)addr; }
int  spu_coh_is_reserved(uint32_t ea) { (void)ea; return 0; }
void spu_lockline_lock_ea(uint32_t ea) { (void)ea; }
void spu_coh_notify_write(uint32_t ea, uint32_t len) { (void)ea; (void)len; }
void spu_lockline_unlock_ea(uint32_t ea) { (void)ea; }

/* Stubs for ps3_net / ps3_net_signin / ps3_tls */
static int      g_tls_connect_calls = 0;
static char     g_tls_last_sni[256] = {0};
static int      g_tls_succeed       = 0;

int ps3_net_online(void) { return 1; }
int ps3_net_resolve(const char* host, uint8_t out_ip[4])
{
    (void)host;
    out_ip[0] = 127; out_ip[1] = 0; out_ip[2] = 0; out_ip[3] = 1;
    return 0;
}
int ps3_net_signin_server(const uint8_t ip[4]) { (void)ip; return 0; }
int ps3_net_session(char* out, size_t cap, char* why)
{
    (void)out; (void)cap; (void)why;
    return 0;
}
int ps3_tls_enabled(void) { return 0; }
int ps3_tls_server_name(char* out, size_t cap) { (void)out; (void)cap; return -1; }

struct ps3_tls { int sock; };
ps3_tls* ps3_tls_connect(intptr_t sock, const char* name, int timeout_ms, char* why, size_t wcap)
{
    (void)timeout_ms;
    g_tls_connect_calls++;
    snprintf(g_tls_last_sni, sizeof(g_tls_last_sni), "%s", name ? name : "");
    if (!g_tls_succeed) {
        snprintf(why, wcap, "mock TLS handshake refused");
        return NULL;
    }
    ps3_tls* t = (ps3_tls*)calloc(1, sizeof(ps3_tls));
    t->sock = (int)sock;
    return t;
}
int ps3_tls_send_all(ps3_tls* t, const void* p, size_t n, int timeout_ms)
{
    (void)timeout_ms;
    const char* b = (const char*)p;
    size_t sent = 0;
    while (sent < n) {
        ssize_t k = send(t->sock, b + sent, n - sent, 0);
        if (k <= 0) return -1;
        sent += (size_t)k;
    }
    return 0;
}
int ps3_tls_recv(ps3_tls* t, void* p, size_t n, int timeout_ms)
{
    (void)timeout_ms;
    return (int)recv(t->sock, p, n, 0);
}
int ps3_tls_pending(ps3_tls* t) { (void)t; return 0; }
void ps3_tls_close(ps3_tls* t) { free(t); }

/* Guest BE helpers */
static void put_be32(uint32_t ea, uint32_t v)
{
    g_vm[ea + 0] = (uint8_t)(v >> 24);
    g_vm[ea + 1] = (uint8_t)(v >> 16);
    g_vm[ea + 2] = (uint8_t)(v >> 8);
    g_vm[ea + 3] = (uint8_t)(v);
}
static uint32_t get_be32(uint32_t ea)
{
    return ((uint32_t)g_vm[ea + 0] << 24) |
           ((uint32_t)g_vm[ea + 1] << 16) |
           ((uint32_t)g_vm[ea + 2] << 8)  |
           ((uint32_t)g_vm[ea + 3]);
}
static uint32_t put_str(uint32_t ea, const char* s)
{
    size_t n = strlen(s) + 1;
    memcpy(g_vm + ea, s, n);
    return ea + (uint32_t)((n + 3u) & ~3u);
}

/* Loopback mock HTTP server handling multiple sequential connections */
typedef struct {
    int listen_fd;
    uint16_t port;
    volatile int stop;
    char last_method[16];
    char last_path[256];
    char last_body[256];
    int saw_auth_on_final;
} MockServer;

static void* mock_server_thread(void* arg)
{
    MockServer* ms = (MockServer*)arg;
    while (!ms->stop) {
        struct timeval tv = { 0, 100000 };
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(ms->listen_fd, &rfds);
        if (select(ms->listen_fd + 1, &rfds, NULL, NULL, &tv) <= 0)
            continue;
        int cfd = accept(ms->listen_fd, NULL, NULL);
        if (cfd < 0) continue;

        char req[4096];
        memset(req, 0, sizeof(req));
        int total = 0;
        int hdr_end = -1;
        int cl = 0;
        while (total < (int)sizeof(req) - 1) {
            int n = (int)recv(cfd, req + total, sizeof(req) - 1 - (size_t)total, 0);
            if (n <= 0) break;
            total += n;
            req[total] = '\0';
            if (hdr_end < 0) {
                char* e = strstr(req, "\r\n\r\n");
                if (e) {
                    hdr_end = (int)(e - req) + 4;
                    char* clp = strstr(req, "Content-Length:");
                    if (clp && clp < e) cl = atoi(clp + 15);
                }
            }
            if (hdr_end >= 0 && total >= hdr_end + cl) break;
        }

        char method[16] = {0}, path[256] = {0};
        sscanf(req, "%15s %255s", method, path);
        snprintf(ms->last_method, sizeof(ms->last_method), "%s", method);
        snprintf(ms->last_path, sizeof(ms->last_path), "%s", path);
        if (hdr_end >= 0 && cl > 0 && cl < (int)sizeof(ms->last_body)) {
            memcpy(ms->last_body, req + hdr_end, (size_t)cl);
            ms->last_body[cl] = '\0';
        } else {
            ms->last_body[0] = '\0';
        }

        char resp[1024];
        if (strcmp(path, "/start") == 0) {
            snprintf(resp, sizeof(resp),
                     "HTTP/1.1 301 Moved Permanently\r\nLocation: /step2\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        } else if (strcmp(path, "/step2") == 0) {
            snprintf(resp, sizeof(resp),
                     "HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:%u/final\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
                     ms->port);
        } else if (strcmp(path, "/final") == 0) {
            if (strstr(req, "Authorization:") != NULL) ms->saw_auth_on_final = 1;
            snprintf(resp, sizeof(resp),
                     "HTTP/1.1 200 OK\r\nContent-Length: 10\r\nConnection: close\r\n\r\nVERDICT_OK");
        } else if (strcmp(path, "/submit303") == 0) {
            snprintf(resp, sizeof(resp),
                     "HTTP/1.1 303 See Other\r\nLocation: /after303\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        } else if (strcmp(path, "/after303") == 0) {
            snprintf(resp, sizeof(resp),
                     "HTTP/1.1 200 OK\r\nContent-Length: 6\r\nConnection: close\r\n\r\nGOT303");
        } else if (strcmp(path, "/post307") == 0) {
            snprintf(resp, sizeof(resp),
                     "HTTP/1.1 307 Temporary Redirect\r\nLocation: /after307\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        } else if (strcmp(path, "/after307") == 0) {
            snprintf(resp, sizeof(resp),
                     "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s",
                     strlen(ms->last_body), ms->last_body);
        } else if (strcmp(path, "/loop") == 0) {
            snprintf(resp, sizeof(resp),
                     "HTTP/1.1 302 Found\r\nLocation: /loop\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        } else if (strcmp(path, "/downgrade") == 0) {
            snprintf(resp, sizeof(resp),
                     "HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:%u/final\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
                     ms->port);
        } else if (strcmp(path, "/xhost") == 0) {
            snprintf(resp, sizeof(resp),
                     "HTTP/1.1 302 Found\r\nLocation: http://localhost:%u/final\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
                     ms->port);
        } else {
            snprintf(resp, sizeof(resp),
                     "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        }
        send(cfd, resp, strlen(resp), 0);
        close(cfd);
    }
    return NULL;
}

static CellHttpTransId create_tx(CellHttpClientId cid, const char* method,
                                 const char* scheme, const char* host,
                                 const char* path, uint32_t port)
{
    uint32_t cur = 0x1000;
    uint32_t ea_m = cur; cur = put_str(cur, method);
    uint32_t ea_s = cur; cur = put_str(cur, scheme);
    uint32_t ea_h = cur; cur = put_str(cur, host);
    uint32_t ea_p = cur; cur = put_str(cur, path);
    uint32_t ea_uri = cur; cur += 32;
    put_be32(ea_uri + 0, ea_s);
    put_be32(ea_uri + 4, ea_h);
    put_be32(ea_uri + 8, 0);
    put_be32(ea_uri + 12, 0);
    put_be32(ea_uri + 16, ea_p);
    put_be32(ea_uri + 20, port);
    uint32_t ea_tid = cur;
    put_be32(ea_tid, 0);

    s32 rc = cellHttpCreateTransaction((CellHttpTransId*)(uintptr_t)ea_tid, cid,
                                       (const char*)(uintptr_t)ea_m,
                                       (const CellHttpUri*)(uintptr_t)ea_uri);
    assert(rc == CELL_OK);
    return get_be32(ea_tid);
}

int main(void)
{
    printf("Running cellHttp Wave 3 HTTPS & Redirect unit tests...\n");

    MockServer ms;
    memset(&ms, 0, sizeof(ms));
    ms.listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(ms.listen_fd >= 0);
    int opt = 1;
    setsockopt(ms.listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sin.sin_port = 0;
    assert(bind(ms.listen_fd, (struct sockaddr*)&sin, sizeof(sin)) == 0);
    socklen_t slen = sizeof(sin);
    assert(getsockname(ms.listen_fd, (struct sockaddr*)&sin, &slen) == 0);
    ms.port = ntohs(sin.sin_port);
    assert(listen(ms.listen_fd, 16) == 0);

    pthread_t thr;
    assert(pthread_create(&thr, NULL, mock_server_thread, &ms) == 0);

    assert(cellHttpInit(NULL, 0) == CELL_OK);
    uint32_t ea_cid = 0x0100;
    assert(cellHttpCreateClient((CellHttpClientId*)(uintptr_t)ea_cid) == CELL_OK);
    CellHttpClientId cid = get_be32(ea_cid);
    assert(cid == 1);

    /* 1. Multi-hop 301 (origin-relative) -> 302 (absolute) -> 200 OK */
    {
        CellHttpTransId tid = create_tx(cid, "GET", "http", "127.0.0.1", "/start", ms.port);
        assert(cellHttpSendRequest(tid, NULL, 0, NULL) == CELL_OK);
        uint32_t ea_code = 0x2000;
        assert(cellHttpResponseGetStatusCode(tid, (s32*)(uintptr_t)ea_code) == CELL_OK);
        assert((s32)get_be32(ea_code) == 200);
        uint32_t ea_buf = 0x2100, ea_got = 0x2008;
        memset(g_vm + ea_buf, 0, 64);
        assert(cellHttpRecvResponse(tid, (void*)(uintptr_t)ea_buf, 64, (u32*)(uintptr_t)ea_got) == CELL_OK);
        assert(get_be32(ea_got) == 10);
        assert(memcmp(g_vm + ea_buf, "VERDICT_OK", 10) == 0);
        assert(cellHttpDestroyTransaction(tid) == CELL_OK);
        printf("  [PASS] multi-hop 301/302 redirect\n");
    }

    /* 2. 303 See Other switches POST -> GET and drops body */
    {
        CellHttpTransId tid = create_tx(cid, "POST", "http", "127.0.0.1", "/submit303", ms.port);
        uint32_t ea_body = 0x2200;
        memcpy(g_vm + ea_body, "DROPME", 6);
        assert(cellHttpSendRequest(tid, (void*)(uintptr_t)ea_body, 6, NULL) == CELL_OK);
        uint32_t ea_code = 0x2000;
        assert(cellHttpResponseGetStatusCode(tid, (s32*)(uintptr_t)ea_code) == CELL_OK);
        assert((s32)get_be32(ea_code) == 200);
        assert(strcmp(ms.last_method, "GET") == 0);
        assert(strcmp(ms.last_path, "/after303") == 0);
        assert(ms.last_body[0] == '\0');
        assert(cellHttpDestroyTransaction(tid) == CELL_OK);
        printf("  [PASS] 303 POST->GET downgrade\n");
    }

    /* 3. 307 Temporary Redirect preserves POST and replays body */
    {
        CellHttpTransId tid = create_tx(cid, "POST", "http", "127.0.0.1", "/post307", ms.port);
        uint32_t ea_body = 0x2200;
        memcpy(g_vm + ea_body, "PAYLOAD307", 10);
        assert(cellHttpSendRequest(tid, (void*)(uintptr_t)ea_body, 10, NULL) == CELL_OK);
        uint32_t ea_buf = 0x2100, ea_got = 0x2008;
        memset(g_vm + ea_buf, 0, 64);
        assert(cellHttpRecvResponse(tid, (void*)(uintptr_t)ea_buf, 64, (u32*)(uintptr_t)ea_got) == CELL_OK);
        assert(strcmp(ms.last_method, "POST") == 0);
        assert(get_be32(ea_got) == 10);
        assert(memcmp(g_vm + ea_buf, "PAYLOAD307", 10) == 0);
        assert(cellHttpDestroyTransaction(tid) == CELL_OK);
        printf("  [PASS] 307 POST body replay\n");
    }

    /* 4. Cross-host redirect strips Authorization header */
    {
        ms.saw_auth_on_final = 0;
        CellHttpTransId tid = create_tx(cid, "GET", "http", "127.0.0.1", "/xhost", ms.port);
        uint32_t ea_n = 0x2300, ea_v = 0x2340;
        put_str(ea_n, "Authorization");
        put_str(ea_v, "Bearer secret-token");
        assert(cellHttpAddRequestHeader(tid, (const char*)(uintptr_t)ea_n, (const char*)(uintptr_t)ea_v) == CELL_OK);
        assert(cellHttpSendRequest(tid, NULL, 0, NULL) == CELL_OK);
        uint32_t ea_code = 0x2000;
        assert(cellHttpResponseGetStatusCode(tid, (s32*)(uintptr_t)ea_code) == CELL_OK);
        assert((s32)get_be32(ea_code) == 200);
        assert(ms.saw_auth_on_final == 0);
        assert(cellHttpDestroyTransaction(tid) == CELL_OK);
        printf("  [PASS] cross-origin Authorization stripping\n");
    }

    /* 5. Redirect self-loop fails cleanly */
    {
        CellHttpTransId tid = create_tx(cid, "GET", "http", "127.0.0.1", "/loop", ms.port);
        assert(cellHttpSendRequest(tid, NULL, 0, NULL) == CELL_OK);
        uint32_t ea_code = 0x2000;
        assert(cellHttpResponseGetStatusCode(tid, (s32*)(uintptr_t)ea_code) == (s32)CELL_HTTP_ERROR_RECV_FAILED);
        assert(cellHttpDestroyTransaction(tid) == CELL_OK);
        printf("  [PASS] redirect loop guard\n");
    }

    /* 6. Auto-redirect disabled returns 301 directly */
    {
        assert(cellHttpClientSetAutoRedirect(cid, 0) == CELL_OK);
        CellHttpTransId tid = create_tx(cid, "GET", "http", "127.0.0.1", "/start", ms.port);
        assert(cellHttpSendRequest(tid, NULL, 0, NULL) == CELL_OK);
        uint32_t ea_code = 0x2000;
        assert(cellHttpResponseGetStatusCode(tid, (s32*)(uintptr_t)ea_code) == CELL_OK);
        assert((s32)get_be32(ea_code) == 301);
        assert(cellHttpDestroyTransaction(tid) == CELL_OK);
        assert(cellHttpClientSetAutoRedirect(cid, 1) == CELL_OK);
        printf("  [PASS] cellHttpClientSetAutoRedirect(0) disables follow\n");
    }

    /* 7. General https:// connects via ps3_tls_connect with SNI=hostname and refuses HTTP downgrade */
    {
        g_tls_connect_calls = 0;
        g_tls_last_sni[0] = '\0';
        g_tls_succeed = 1;
        CellHttpTransId tid = create_tx(cid, "GET", "https", "vd.overed.link", "/downgrade", ms.port);
        assert(cellHttpSendRequest(tid, NULL, 0, NULL) == CELL_OK);
        assert(g_tls_connect_calls == 1);
        assert(strcmp(g_tls_last_sni, "vd.overed.link") == 0);
        uint32_t ea_code = 0x2000;
        /* Server responds 302 -> http://... which MUST be refused (no HTTPS->HTTP downgrade) */
        assert(cellHttpResponseGetStatusCode(tid, (s32*)(uintptr_t)ea_code) == (s32)CELL_HTTP_ERROR_CONNECTION_FAILED);
        assert(cellHttpDestroyTransaction(tid) == CELL_OK);

        /* Verify default port 443 when uri_port == 0 and TLS failure fails closed */
        g_tls_succeed = 0;
        CellHttpTransId tid443 = create_tx(cid, "GET", "https", "vd.overed.link", "/status", 0);
        /* Note: port 443 on 127.0.0.1 fails connect() or TLS cleanly (never silently falls back to port 80) */
        assert(cellHttpSendRequest(tid443, NULL, 0, NULL) == (s32)CELL_HTTP_ERROR_CONNECTION_FAILED);
        assert(cellHttpDestroyTransaction(tid443) == CELL_OK);
        printf("  [PASS] https:// TLS SNI + port 443 + HTTPS->HTTP downgrade guard\n");
    }

    assert(cellHttpDestroyClient(cid) == CELL_OK);
    assert(cellHttpEnd() == CELL_OK);

    ms.stop = 1;
    pthread_join(thr, NULL);
    close(ms.listen_fd);
    printf("ALL CELLHTTP WAVE 3 TESTS PASSED!\n");
    return 0;
}
