#define _GNU_SOURCE

#include "stronghold/sh_server.h"
#include "stronghold/sh_deflate.h"
#include "stronghold/sh_cluster.h"
#include "stronghold/sh_persist.h"
#include "stronghold/sh_live_match.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* =========================================================================
 * Test Harness
 * ========================================================================= */

static int g_pass = 0;
static int g_fail = 0;

#define ASSERT_TRUE(cond, msg) do { \
    if (cond) { g_pass++; } \
    else { \
        g_fail++; \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
    } \
} while (0)

#define ASSERT_EQ_INT(a, b, msg) do { \
    long long _a = (long long)(a), _b = (long long)(b); \
    if (_a == _b) { g_pass++; } \
    else { \
        g_fail++; \
        fprintf(stderr, "FAIL [%s:%d]: %s (got %lld, expected %lld)\n", \
                __FILE__, __LINE__, (msg), _a, _b); \
    } \
} while (0)

#define ASSERT_STR_CONTAINS(haystack, needle, msg) do { \
    const char *_h = (haystack); \
    if (_h && strstr(_h, (needle)) != NULL) { g_pass++; } \
    else { \
        g_fail++; \
        fprintf(stderr, "FAIL [%s:%d]: %s (missing '%s' in '%.200s')\n", \
                __FILE__, __LINE__, (msg), (needle), _h ? _h : "(null)"); \
    } \
} while (0)

static int64_t mono_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + (int64_t)(ts.tv_nsec / 1000);
}

static int count_open_fds(void) {
    DIR *d = opendir("/proc/self/fd");
    if (!d) return -1;
    int cnt = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] != '.') cnt++;
    }
    closedir(d);
    return cnt;
}

static void *server_thread_fn(void *arg) {
    ShServer *srv = (ShServer *)arg;
    (void)sh_server_run(srv);
    return NULL;
}

/* =========================================================================
 * Blocking Loopback TCP & RFC 6455 Client Helpers
 * ========================================================================= */

static int tcp_connect_loopback(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    struct timeval tv;
    tv.tv_sec = 3;
    tv.tv_usec = 0;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static bool write_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(fd, p + sent, len - sent);
        if (n > 0) sent += (size_t)n;
        else if (n < 0 && errno == EINTR) continue;
        else return false;
    }
    return true;
}

static ssize_t read_http_full(int fd, char *out, size_t cap) {
    size_t got = 0;
    while (got + 1 < cap) {
        ssize_t n = read(fd, out + got, cap - 1 - got);
        if (n > 0) got += (size_t)n;
        else if (n == 0) break;
        else if (errno == EINTR) continue;
        else return -1;
    }
    out[got] = '\0';
    return (ssize_t)got;
}

static bool http_raw_req(uint16_t port, const char *raw_req, char *out, size_t cap) {
    int fd = tcp_connect_loopback(port);
    if (fd < 0) return false;
    bool ok = write_all(fd, raw_req, strlen(raw_req)) && read_http_full(fd, out, cap) > 0;
    close(fd);
    return ok;
}

static bool http_get(uint16_t port, const char *path, char *out, size_t cap) {
    char req[8192];
    int n = snprintf(req, sizeof(req),
                     "GET %s HTTP/1.1\r\n"
                     "Host: localhost\r\n"
                     "Connection: close\r\n"
                     "\r\n",
                     path);
    if (n <= 0 || (size_t)n >= sizeof(req)) return false;
    return http_raw_req(port, req, out, cap);
}

static bool http_head(uint16_t port, const char *path, char *out, size_t cap) {
    char req[1024];
    int n = snprintf(req, sizeof(req),
                     "HEAD %s HTTP/1.1\r\n"
                     "Host: localhost\r\n"
                     "Connection: close\r\n"
                     "\r\n",
                     path);
    if (n <= 0 || (size_t)n >= sizeof(req)) return false;
    return http_raw_req(port, req, out, cap);
}

typedef struct TestWsClient {
    int      fd;
    uint8_t  rx[65536];
    size_t   rx_len;
    uint32_t mask_seq;
} TestWsClient;

static bool ws_connect_ex(
    TestWsClient *c, uint16_t port, const char *path,
    const char *ws_key, const char *proto_hdr, const char *ext_hdr,
    char *out_hdr, size_t out_hdr_cap)
{
    memset(c, 0, sizeof(*c));
    c->fd = tcp_connect_loopback(port);
    c->mask_seq = 0x13579BDFu;
    if (c->fd < 0) return false;

    const char *key = ws_key ? ws_key : "dGhlIHNhbXBsZSBub25jZQ==";
    char req[1536];
    int n = snprintf(req, sizeof(req),
                     "GET %s HTTP/1.1\r\n"
                     "Host: localhost\r\n"
                     "Upgrade: websocket\r\n"
                     "Connection: Upgrade\r\n"
                     "Sec-WebSocket-Key: %s\r\n"
                     "Sec-WebSocket-Version: 13\r\n",
                     path ? path : "/ws", key);
    if (proto_hdr && proto_hdr[0]) {
        n += snprintf(req + n, sizeof(req) - (size_t)n,
                      "Sec-WebSocket-Protocol: %s\r\n", proto_hdr);
    }
    if (ext_hdr && ext_hdr[0]) {
        n += snprintf(req + n, sizeof(req) - (size_t)n,
                      "Sec-WebSocket-Extensions: %s\r\n", ext_hdr);
    }
    n += snprintf(req + n, sizeof(req) - (size_t)n, "\r\n");

    if (!write_all(c->fd, req, (size_t)n)) {
        close(c->fd);
        c->fd = -1;
        return false;
    }

    /* Read until \r\n\r\n */
    size_t hdr_end = 0;
    while (c->rx_len < sizeof(c->rx)) {
        ssize_t r = read(c->fd, c->rx + c->rx_len, sizeof(c->rx) - c->rx_len);
        if (r <= 0) {
            if (r < 0 && errno == EINTR) continue;
            close(c->fd);
            c->fd = -1;
            return false;
        }
        c->rx_len += (size_t)r;
        for (size_t i = 0; i + 3 < c->rx_len; i++) {
            if (c->rx[i] == '\r' && c->rx[i + 1] == '\n' &&
                c->rx[i + 2] == '\r' && c->rx[i + 3] == '\n') {
                hdr_end = i + 4;
                break;
            }
        }
        if (hdr_end > 0) break;
    }
    if (hdr_end == 0) {
        close(c->fd);
        c->fd = -1;
        return false;
    }

    if (out_hdr && out_hdr_cap > 0) {
        size_t cp = hdr_end < (out_hdr_cap - 1) ? hdr_end : (out_hdr_cap - 1);
        memcpy(out_hdr, c->rx, cp);
        out_hdr[cp] = '\0';
    }
    bool is_101 = (hdr_end >= 12 && memcmp(c->rx, "HTTP/1.1 101", 12) == 0);
    size_t rem = c->rx_len - hdr_end;
    if (rem > 0) memmove(c->rx, c->rx + hdr_end, rem);
    c->rx_len = rem;
    if (!is_101) {
        close(c->fd);
        c->fd = -1;
        return false;
    }
    return true;
}

static bool ws_connect(
    TestWsClient *c, uint16_t port, const char *path,
    const char *ws_key, const char *proto_hdr, char *out_hdr, size_t out_hdr_cap)
{
    return ws_connect_ex(c, port, path, ws_key, proto_hdr, NULL, out_hdr, out_hdr_cap);
}

static void ws_close(TestWsClient *c) {
    if (c->fd >= 0) {
        uint8_t close_frame[16];
        uint8_t code[2] = { 0x03, 0xE8 }; /* 1000 */
        size_t flen = sh_ws_frame_encode_masked(
            close_frame, sizeof(close_frame), SH_WS_OP_CLOSE, true, false,
            0xAABBCCDDu, code, 2u);
        (void)write_all(c->fd, close_frame, flen);
        close(c->fd);
        c->fd = -1;
    }
}

static bool ws_send_frame_ex(TestWsClient *c, uint8_t opcode, bool rsv1, const void *data, size_t len) {
    uint8_t buf[65560];
    c->mask_seq = c->mask_seq * 1664525u + 1013904223u;
    uint32_t mkey = c->mask_seq ? c->mask_seq : 0xCAFEBABEu;
    size_t flen = sh_ws_frame_encode_masked(
        buf, sizeof(buf), opcode, true, rsv1, mkey, (const uint8_t *)data, len);
    if (flen == 0u) return false;
    return write_all(c->fd, buf, flen);
}

static bool ws_send_frame(TestWsClient *c, uint8_t opcode, const void *data, size_t len) {
    return ws_send_frame_ex(c, opcode, false, data, len);
}

static bool ws_send_text(TestWsClient *c, const char *json) {
    return ws_send_frame(c, SH_WS_OP_TEXT, json, strlen(json));
}

static bool ws_recv_frame_ex(
    TestWsClient *c, uint8_t *out_opcode, uint8_t *out_rsv,
    char *out_buf, size_t out_cap, size_t *out_len)
{
    for (;;) {
        ShWsFrame f;
        ShWsStatus st = sh_ws_parse_frame(c->rx, c->rx_len, 65536u, &f);
        if (st == SH_WS_OK) {
            if (out_opcode) *out_opcode = f.opcode;
            if (out_rsv) *out_rsv = f.rsv;
            size_t plen = (size_t)f.payload_len;
            if (out_buf && out_cap > 0) {
                size_t cp = plen < (out_cap - 1) ? plen : (out_cap - 1);
                if (cp > 0) memcpy(out_buf, f.payload_ptr, cp);
                out_buf[cp] = '\0';
            }
            if (out_len) *out_len = plen;
            size_t rem = c->rx_len - f.total_len;
            if (rem > 0) memmove(c->rx, c->rx + f.total_len, rem);
            c->rx_len = rem;
            return true;
        }
        if (st != SH_WS_NEED_MORE) return false;
        if (c->rx_len >= sizeof(c->rx)) return false;
        ssize_t r = read(c->fd, c->rx + c->rx_len, sizeof(c->rx) - c->rx_len);
        if (r > 0) {
            c->rx_len += (size_t)r;
        } else if (r < 0 && errno == EINTR) {
            continue;
        } else {
            return false;
        }
    }
}

static bool ws_recv_frame(
    TestWsClient *c, uint8_t *out_opcode, char *out_buf, size_t out_cap, size_t *out_len)
{
    return ws_recv_frame_ex(c, out_opcode, NULL, out_buf, out_cap, out_len);
}

/* Receive next TEXT frame, skipping any interleaved server PING or presence.state frames */
static bool ws_recv_text_expect(TestWsClient *c, const char *skip_type, char *out, size_t cap) {
    for (int tries = 0; tries < 16; tries++) {
        uint8_t op = 0;
        size_t len = 0;
        if (!ws_recv_frame(c, &op, out, cap, &len)) return false;
        if (op == SH_WS_OP_PING) {
            (void)ws_send_frame(c, SH_WS_OP_PONG, out, len);
            continue;
        }
        if (op == SH_WS_OP_TEXT && skip_type &&
            (strstr(out, skip_type) != NULL ||
             (strcmp(skip_type, "presence.state") == 0 &&
              (strstr(out, "\"t\":\"id.token\"") != NULL || strstr(out, "\"t\":\"queue.state\"") != NULL)))) {
            continue;
        }
        if (op == SH_WS_OP_TEXT) return true;
    }
    return false;
}

static bool extract_json_str_field(const char *json, const char *key, char *out, size_t cap) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    size_t i = 0;
    while (p[i] && p[i] != '"' && i + 1 < cap) {
        out[i] = p[i];
        i++;
    }
    out[i] = '\0';
    return p[i] == '"';
}

static bool extract_json_u32_field(const char *json, const char *key, uint32_t *out) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    char *end = NULL;
    unsigned long v = strtoul(p, &end, 10);
    if (end == p) return false;
    *out = (uint32_t)v;
    return true;
}

/* =========================================================================
 * Test 1: Pure-C RFC 3174 SHA-1, Base64 & RFC 6455 Handshake Vector
 * ========================================================================= */

static void test_sha1_and_rfc6455_vector(void) {
    /* SHA-1("abc") = a9993e36 4706816a ba3e2571 7850c26c 9cd0d89d */
    uint8_t d[20];
    sh_sha1((const uint8_t *)"abc", 3u, d);
    static const uint8_t exp_abc[20] = {
        0xa9, 0x99, 0x3e, 0x36, 0x47, 0x06, 0x81, 0x6a, 0xba, 0x3e,
        0x25, 0x71, 0x78, 0x50, 0xc2, 0x6c, 0x9c, 0xd0, 0xd8, 0x9d
    };
    ASSERT_TRUE(memcmp(d, exp_abc, 20u) == 0, "SHA-1('abc') matches FIPS 180-1 vector");

    /* RFC 6455 Section 1.3 exact Sec-WebSocket-Accept vector */
    char accept[29];
    bool ok = sh_ws_compute_accept("dGhlIHNhbXBsZSBub25jZQ==", 24u, accept);
    ASSERT_TRUE(ok, "sh_ws_compute_accept succeeds");
    ASSERT_TRUE(strcmp(accept, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") == 0,
                "RFC 6455 Sec-WebSocket-Accept exact match");
}

/* =========================================================================
 * Test 2: Live Loopback HTTP (/healthz, /metrics, sendfile static + sandbox)
 * ========================================================================= */

static void test_http_and_static_server(void) {
    char pub_tpl[] = "/tmp/sh_srv_pub_XXXXXX";
    char *pub_dir = mkdtemp(pub_tpl);
    ASSERT_TRUE(pub_dir != NULL, "created temp public dir");
    if (!pub_dir) return;

    char fpath[256];
    snprintf(fpath, sizeof(fpath), "%s/index.html", pub_dir);
    FILE *f = fopen(fpath, "wb");
    if (f) { fputs("<!doctype html><h1>Stronghold</h1>", f); fclose(f); }
    snprintf(fpath, sizeof(fpath), "%s/app.js", pub_dir);
    f = fopen(fpath, "wb");
    if (f) { fputs("console.log('stronghold-c');", f); fclose(f); }
    snprintf(fpath, sizeof(fpath), "%s/style.css", pub_dir);
    f = fopen(fpath, "wb");
    if (f) { fputs("body{margin:0}", f); fclose(f); }

    ShServerConfig cfg;
    sh_server_config_default(&cfg);
    cfg.port = 0;
    cfg.bind_loopback = true;
    cfg.public_dir = pub_dir;
    cfg.max_conns = 256;

    ShServer *srv = sh_server_create(&cfg);
    ASSERT_TRUE(srv != NULL, "sh_server_create succeeded");
    ASSERT_EQ_INT(sh_server_listen(srv), 0, "sh_server_listen(port=0) succeeded");
    uint16_t port = sh_server_port(srv);
    ASSERT_TRUE(port > 0, "ephemeral port assigned");

    pthread_t th;
    ASSERT_EQ_INT(pthread_create(&th, NULL, server_thread_fn, srv), 0, "server thread started");

    char resp[8192];
    ASSERT_TRUE(http_get(port, "/healthz", resp, sizeof(resp)), "GET /healthz succeeded");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "/healthz 200 OK");
    ASSERT_STR_CONTAINS(resp, "\"ok\":true", "/healthz ok:true");
    ASSERT_STR_CONTAINS(resp, "\"online\":0", "/healthz online:0");

    ASSERT_TRUE(http_get(port, "/metrics", resp, sizeof(resp)), "GET /metrics succeeded");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "/metrics 200 OK");
    ASSERT_STR_CONTAINS(resp, "\"rx_frames\":", "/metrics has rx_frames");
    ASSERT_STR_CONTAINS(resp, "\"tx_frames\":", "/metrics has tx_frames");
    ASSERT_STR_CONTAINS(resp, "\"dropped_snaps\":", "/metrics has dropped_snaps");
    ASSERT_STR_CONTAINS(resp, "\"rss_kb\":", "/metrics has rss_kb");

    /* Static files via zero-copy sendfile */
    ASSERT_TRUE(http_get(port, "/", resp, sizeof(resp)), "GET / succeeded");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "GET / 200 OK");
    ASSERT_STR_CONTAINS(resp, "text/html", "GET / text/html MIME");
    ASSERT_STR_CONTAINS(resp, "<h1>Stronghold</h1>", "GET / serves index.html body");

    ASSERT_TRUE(http_get(port, "/app.js", resp, sizeof(resp)), "GET /app.js succeeded");
    ASSERT_STR_CONTAINS(resp, "text/javascript; charset=utf-8", "GET /app.js JS MIME");
    ASSERT_STR_CONTAINS(resp, "stronghold-c", "GET /app.js body");

    ASSERT_TRUE(http_get(port, "/style.css", resp, sizeof(resp)), "GET /style.css succeeded");
    ASSERT_STR_CONTAINS(resp, "text/css", "GET /style.css CSS MIME");

    /* Path traversal sandbox checks */
    ASSERT_TRUE(http_get(port, "/../etc/passwd", resp, sizeof(resp)), "GET traversal responded");
    ASSERT_STR_CONTAINS(resp, "403 Forbidden", "dotdot traversal blocked with 403");

    ASSERT_TRUE(http_get(port, "/%2e%2e/etc/passwd", resp, sizeof(resp)), "GET encoded traversal responded");
    ASSERT_STR_CONTAINS(resp, "403 Forbidden", "percent-encoded traversal blocked with 403");

    ASSERT_TRUE(http_get(port, "/nonexistent.wasm", resp, sizeof(resp)), "GET missing responded");
    ASSERT_STR_CONTAINS(resp, "404 Not Found", "missing file returns 404");

    sh_server_stop(srv);
    pthread_join(th, NULL);
    sh_server_destroy(srv);

    snprintf(fpath, sizeof(fpath), "%s/index.html", pub_dir); unlink(fpath);
    snprintf(fpath, sizeof(fpath), "%s/app.js", pub_dir);     unlink(fpath);
    snprintf(fpath, sizeof(fpath), "%s/style.css", pub_dir);  unlink(fpath);
    rmdir(pub_dir);
}

/* =========================================================================
 * Test 3: Live Loopback WebSocket Handshake, Lobby & Matchmaker E2E
 * ========================================================================= */

static bool ws_recv_matching(
    TestWsClient *c, const char *must1, const char *must2,
    char *out, size_t cap, int max_reads);

static void test_ws_lobby_and_matchmaker_e2e(void) {
    ShServerConfig cfg;
    sh_server_config_default(&cfg);
    cfg.port = 0;
    cfg.bind_loopback = true;
    cfg.max_conns = 512;

    ShServer *srv = sh_server_create(&cfg);
    ASSERT_TRUE(srv != NULL, "E2E server created");
    ASSERT_EQ_INT(sh_server_listen(srv), 0, "E2E server listening");
    uint16_t port = sh_server_port(srv);

    pthread_t th;
    ASSERT_EQ_INT(pthread_create(&th, NULL, server_thread_fn, srv), 0, "E2E thread started");

    /* 1. Verify exact RFC 6455 handshake & subprotocol negotiation */
    TestWsClient c1, c2, c3;
    char hdr[1024];
    ASSERT_TRUE(ws_connect(&c1, port, "/ws", "dGhlIHNhbXBsZSBub25jZQ==", "sp.plain", hdr, sizeof(hdr)),
                "c1 WS handshake 101");
    ASSERT_STR_CONTAINS(hdr, "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=",
                        "c1 exact RFC 6455 Sec-WebSocket-Accept");
    ASSERT_STR_CONTAINS(hdr, "Sec-WebSocket-Protocol: sp.plain",
                        "c1 negotiated sp.plain");

    ASSERT_TRUE(ws_connect(&c2, port, "/ws", NULL, NULL, hdr, sizeof(hdr)), "c2 WS handshake 101");
    ASSERT_TRUE(ws_connect(&c3, port, "/ws", NULL, "sp.plain", hdr, sizeof(hdr)), "c3 WS handshake 101");

    char msg[16384];
    /* 2. hello -> welcome on c1, c2, c3 */
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"hello\",\"playerId\":\"alice\",\"name\":\"Alice\",\"playerCapacityVersion\":\"capacity-3\",\"rid\":1}"),
                "c1 send hello");
    ASSERT_TRUE(ws_recv_text_expect(&c1, "presence.state", msg, sizeof(msg)), "c1 recv welcome");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"welcome\"", "c1 welcome type");
    ASSERT_STR_CONTAINS(msg, "\"playerId\":\"alice\"", "c1 welcome playerId");
    ASSERT_STR_CONTAINS(msg, "\"rid\":1", "c1 welcome rid echo");
    ASSERT_STR_CONTAINS(msg, "\"version\":1", "c1 welcome version");
    ASSERT_STR_CONTAINS(msg, "\"resumed\":false", "c1 welcome resumed");

    ASSERT_TRUE(ws_send_text(&c2, "{\"t\":\"hello\",\"playerId\":\"bob\",\"name\":\"Bob\",\"playerCapacityVersion\":\"capacity-3\"}"), "c2 send hello");
    ASSERT_TRUE(ws_recv_text_expect(&c2, "presence.state", msg, sizeof(msg)), "c2 recv welcome");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"welcome\"", "c2 welcome type");
    ASSERT_STR_CONTAINS(msg, "\"playerId\":\"bob\"", "c2 welcome playerId");

    ASSERT_TRUE(ws_send_text(&c3, "{\"t\":\"hello\",\"playerId\":\"carol\",\"name\":\"Carol\",\"playerCapacityVersion\":\"capacity-3\"}"), "c3 send hello");
    ASSERT_TRUE(ws_recv_text_expect(&c3, "presence.state", msg, sizeof(msg)), "c3 recv welcome");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"welcome\"", "c3 welcome type");
    ASSERT_STR_CONTAINS(msg, "\"playerId\":\"carol\"", "c3 welcome playerId");

    /* 3. JSON ping -> pong (echoing rid, c, ts, s) */
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"ping\",\"ts\":4242,\"c\":98765,\"rid\":7}"), "c1 send ping");
    ASSERT_TRUE(ws_recv_text_expect(&c1, "presence.state", msg, sizeof(msg)), "c1 recv pong");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"pong\"", "c1 pong type");
    ASSERT_STR_CONTAINS(msg, "\"ts\":4242", "c1 pong ts echo");
    ASSERT_STR_CONTAINS(msg, "\"c\":98765", "c1 pong c echo");
    ASSERT_STR_CONTAINS(msg, "\"rid\":7", "c1 pong rid echo");
    ASSERT_STR_CONTAINS(msg, "\"s\":", "c1 pong server time s");

    /* 4. RFC 6455 PING -> auto PONG */
    ASSERT_TRUE(ws_send_frame(&c1, SH_WS_OP_PING, "hb1234", 6u), "c1 send WS PING");
    uint8_t rop = 0;
    size_t rlen = 0;
    ASSERT_TRUE(ws_recv_frame(&c1, &rop, msg, sizeof(msg), &rlen), "c1 recv WS PONG");
    ASSERT_EQ_INT(rop, SH_WS_OP_PONG, "WS PING answered with WS PONG");
    ASSERT_TRUE(rlen == 6u && memcmp(msg, "hb1234", 6u) == 0, "WS PONG echoed exact payload");

    /* 5. Binary frame rejected with BAD_MSG (socket stays open!) */
    uint8_t bin_payload[4] = { 0xDE, 0xAD, 0xBE, 0xEF };
    ASSERT_TRUE(ws_send_frame(&c1, SH_WS_OP_BIN, bin_payload, 4u), "c1 send binary frame");
    ASSERT_TRUE(ws_recv_text_expect(&c1, "presence.state", msg, sizeof(msg)), "c1 recv binary error");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"error\"", "binary frame rejected with t:error");
    ASSERT_STR_CONTAINS(msg, "\"code\":\"BAD_MSG\"", "binary frame rejected with BAD_MSG");

    /* 6. room.create (coop listed 8p) */
    ASSERT_TRUE(ws_send_text(&c1,
        "{\"t\":\"room.create\",\"mode\":\"coop\",\"difficulty\":\"hard\",\"capacity\":8,\"listed\":true}"),
        "c1 room.create coop 8p listed");
    ASSERT_TRUE(ws_recv_text_expect(&c1, "presence.state", msg, sizeof(msg)), "c1 recv room.state");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"room.state\"", "room.create emitted room.state");
    ASSERT_STR_CONTAINS(msg, "\"listed\":true", "room is listed");
    ASSERT_STR_CONTAINS(msg, "\"difficulty\":\"HARD\"", "room difficulty HARD");

    char code[8];
    ASSERT_TRUE(extract_json_str_field(msg, "code", code, sizeof(code)) && strlen(code) == 4u,
                "extracted 4-char room code");

    /* 7. room.list shows the listed 8p room */
    ASSERT_TRUE(ws_send_text(&c2, "{\"t\":\"room.list\",\"rid\":9}"), "c2 send room.list");
    ASSERT_TRUE(ws_recv_text_expect(&c2, "presence.state", msg, sizeof(msg)), "c2 recv room.list");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"ok\"", "room.list ok reply");
    ASSERT_STR_CONTAINS(msg, code, "room.list contains created room code");
    ASSERT_STR_CONTAINS(msg, "\"capacity\":8", "room.list shows capacity 8");

    /* 8. c2 room.join -> BOTH c1 and c2 receive room.state broadcast */
    char join_cmd[128];
    snprintf(join_cmd, sizeof(join_cmd), "{\"t\":\"room.join\",\"code\":\"%s\"}", code);
    ASSERT_TRUE(ws_send_text(&c2, join_cmd), "c2 send room.join");
    ASSERT_TRUE(ws_recv_text_expect(&c1, "presence.state", msg, sizeof(msg)), "c1 recv join broadcast");
    ASSERT_STR_CONTAINS(msg, "\"playerId\":\"bob\"", "c1 broadcast includes bob");
    ASSERT_TRUE(ws_recv_text_expect(&c2, "presence.state", msg, sizeof(msg)), "c2 recv join broadcast");
    ASSERT_STR_CONTAINS(msg, "\"playerId\":\"alice\"", "c2 broadcast includes alice");
    ASSERT_STR_CONTAINS(msg, "\"playerId\":\"bob\"", "c2 broadcast includes bob");

    /* 9. c2 room.ready -> broadcast to both */
    ASSERT_TRUE(ws_send_text(&c2, "{\"t\":\"room.ready\",\"ready\":true}"), "c2 send room.ready");
    ASSERT_TRUE(ws_recv_text_expect(&c1, "presence.state", msg, sizeof(msg)), "c1 recv ready broadcast");
    ASSERT_STR_CONTAINS(msg, "\"ready\":true", "c1 sees bob ready");
    ASSERT_TRUE(ws_recv_text_expect(&c2, "presence.state", msg, sizeof(msg)), "c2 recv ready broadcast");
    ASSERT_STR_CONTAINS(msg, "\"ready\":true", "c2 sees bob ready");

    /* 10. c1 room.addBot -> broadcast to both, then room.removeBot */
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.addBot\",\"name\":\"TacticianBot\"}"), "c1 room.addBot");
    ASSERT_TRUE(ws_recv_text_expect(&c1, "presence.state", msg, sizeof(msg)), "c1 recv addBot broadcast");
    ASSERT_STR_CONTAINS(msg, "\"isBot\":true", "c1 sees bot");
    ASSERT_STR_CONTAINS(msg, "\"TacticianBot\"", "c1 sees bot name");
    ASSERT_TRUE(ws_recv_text_expect(&c2, "presence.state", msg, sizeof(msg)), "c2 recv addBot broadcast");
    ASSERT_STR_CONTAINS(msg, "\"isBot\":true", "c2 sees bot");

    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.removeBot\",\"seat\":2}"), "c1 room.removeBot seat 2");
    ASSERT_TRUE(ws_recv_text_expect(&c1, "presence.state", msg, sizeof(msg)), "c1 recv removeBot broadcast");
    ASSERT_TRUE(strstr(msg, "\"TacticianBot\"") == NULL, "bot removed from room.state");
    ASSERT_TRUE(ws_recv_text_expect(&c2, "presence.state", msg, sizeof(msg)), "c2 recv removeBot broadcast");

    /* 10b. Verify subprotocol negotiation:
     *  - sp.plain + sp.lanes1.* -> echoes sp.plain (browser compatibility)
     *  - sp.lanes1.* alone (without sp.plain) -> echoes lane token & handles lane framing */
    {
        TestWsClient pc;
        char phdr[512];
        ASSERT_TRUE(ws_connect(&pc, port, "/ws", NULL, "sp.plain, sp.lanes1.sid42.0.0", phdr, sizeof(phdr)),
                    "browser mixed proto WS handshake 101");
        ASSERT_STR_CONTAINS(phdr, "Sec-WebSocket-Protocol: sp.plain",
                            "sp.plain + sp.lanes1.* echoes sp.plain");
        ws_close(&pc);

        TestWsClient pc2;
        ASSERT_TRUE(ws_connect(&pc2, port, "/ws", NULL, "sp.lanes1.sid42.0.0, sp.plain", phdr, sizeof(phdr)),
                    "lanes-first mixed proto WS handshake 101");
        ASSERT_STR_CONTAINS(phdr, "Sec-WebSocket-Protocol: sp.plain",
                            "sp.lanes1.* + sp.plain still echoes sp.plain");
        ws_close(&pc2);

        TestWsClient lc;
        char lhdr[512];
        ASSERT_TRUE(ws_connect(&lc, port, "/ws", NULL, "sp.lanes1.sid42.0.0", lhdr, sizeof(lhdr)),
                    "lanes-only WS handshake 101");
        ASSERT_STR_CONTAINS(lhdr, "Sec-WebSocket-Protocol: sp.lanes1.sid42.0.0",
                            "negotiated sp.lanes1.* when sp.plain absent");
        ASSERT_TRUE(ws_send_text(&lc, "1|{\"t\":\"ping\",\"rid\":99}"), "send seq=1 lane ping");
        ASSERT_TRUE(ws_recv_text_expect(&lc, "presence.state", msg, sizeof(msg)), "recv lane pong");
        ASSERT_STR_CONTAINS(msg, "\"t\":\"pong\"", "lane ping produced pong");
        ASSERT_STR_CONTAINS(msg, "\"rid\":99", "lane ping echoed rid");
        ws_close(&lc);
    }

    /* 11. c1 room.setExperimental (revival + 1.5x enemy HP) */
    ASSERT_TRUE(ws_send_text(&c1,
        "{\"t\":\"room.setExperimental\",\"experimental\":{\"revival\":true,\"capacity\":8,\"enemyHpMul\":1.5}}"),
        "c1 room.setExperimental");
    ASSERT_TRUE(ws_recv_text_expect(&c1, "presence.state", msg, sizeof(msg)), "c1 recv exp broadcast");
    ASSERT_STR_CONTAINS(msg, "\"revival\":{\"enabled\":true}", "revival enabled");
    ASSERT_TRUE(ws_recv_text_expect(&c2, "presence.state", msg, sizeof(msg)), "c2 recv exp broadcast");

    /* 12. c3 room.spectate -> broadcast to c1, c2, c3 */
    char spec_cmd[128];
    snprintf(spec_cmd, sizeof(spec_cmd), "{\"t\":\"room.spectate\",\"code\":\"%s\"}", code);
    ASSERT_TRUE(ws_send_text(&c3, spec_cmd), "c3 room.spectate");
    ASSERT_TRUE(ws_recv_text_expect(&c1, "presence.state", msg, sizeof(msg)), "c1 recv spectate broadcast");
    ASSERT_STR_CONTAINS(msg, "\"playerId\":\"carol\"", "c1 sees spectator carol");
    ASSERT_TRUE(ws_recv_text_expect(&c2, "presence.state", msg, sizeof(msg)), "c2 recv spectate broadcast");
    ASSERT_TRUE(ws_recv_text_expect(&c3, "presence.state", msg, sizeof(msg)), "c3 recv spectate broadcast");

    /* 13. c1 room.setListed false -> room.list empty */
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.setListed\",\"listed\":false}"), "c1 room.setListed false");
    ASSERT_TRUE(ws_recv_text_expect(&c1, "presence.state", msg, sizeof(msg)), "c1 recv unlisted");
    ASSERT_TRUE(ws_recv_text_expect(&c2, "presence.state", msg, sizeof(msg)), "c2 recv unlisted");
    ASSERT_TRUE(ws_recv_text_expect(&c3, "presence.state", msg, sizeof(msg)), "c3 recv unlisted");

    /* 14. c2 room.leave */
    ASSERT_TRUE(ws_send_text(&c2, "{\"t\":\"room.leave\",\"rid\":14}"), "c2 room.leave");
    ASSERT_TRUE(ws_recv_text_expect(&c2, "presence.state", msg, sizeof(msg)), "c2 recv room.leave ok");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"ok\"", "c2 got ok on room.leave");
    ASSERT_STR_CONTAINS(msg, "\"rid\":14", "c2 got rid 14 on room.leave");
    ASSERT_TRUE(ws_recv_text_expect(&c1, "presence.state", msg, sizeof(msg)), "c1 recv leave broadcast");
    ASSERT_TRUE(ws_recv_text_expect(&c3, "presence.state", msg, sizeof(msg)), "c3 recv leave broadcast");

    ws_close(&c1);
    ws_close(&c2);
    ws_close(&c3);

    /* 15. Matchmaker E2E: 4 real TCP clients queue.join -> queue.offer -> queue.accept -> room.state */
    TestWsClient q[4];
    for (int i = 0; i < 4; i++) {
        ASSERT_TRUE(ws_connect(&q[i], port, "/ws", NULL, "sp.plain", NULL, 0), "q[i] connected");
        char hmsg[128];
        snprintf(hmsg, sizeof(hmsg), "{\"t\":\"hello\",\"playerId\":\"qp%d\",\"name\":\"QPlayer%d\"}", i, i);
        ASSERT_TRUE(ws_send_text(&q[i], hmsg), "q[i] hello");
        ASSERT_TRUE(ws_recv_text_expect(&q[i], "presence.state", msg, sizeof(msg)), "q[i] welcome");
        ASSERT_STR_CONTAINS(msg, "\"t\":\"welcome\"", "q[i] got welcome");
    }

    for (int i = 0; i < 4; i++) {
        ASSERT_TRUE(ws_send_text(&q[i],
            "{\"t\":\"queue.join\",\"difficulties\":[\"normal\"],\"capacities\":[4],\"rules\":[\"standard\"]}"),
            "q[i] queue.join");
        ASSERT_TRUE(ws_recv_matching(&q[i], "\"t\":\"queue.joined\"", NULL, msg, sizeof(msg), 6), "q[i] got queue.joined");
    }

    /* All 4 should now receive queue.offer */
    uint32_t offer_id = 0;
    for (int i = 0; i < 4; i++) {
        ASSERT_TRUE(ws_recv_matching(&q[i], "\"t\":\"queue.offer\"", NULL, msg, sizeof(msg), 6), "q[i] got queue.offer");
        uint32_t oid = 0;
        ASSERT_TRUE(extract_json_u32_field(msg, "offerId", &oid) && oid > 0u, "offerId extracted");
        if (i == 0) offer_id = oid;
        else ASSERT_EQ_INT(oid, offer_id, "all 4 clients received same offerId");
    }

    /* All 4 accept -> matchmade room created and broadcast */
    for (int i = 0; i < 4; i++) {
        char acc[128];
        snprintf(acc, sizeof(acc), "{\"t\":\"queue.accept\",\"offerId\":%u}", offer_id);
        ASSERT_TRUE(ws_send_text(&q[i], acc), "q[i] queue.accept");
        ASSERT_TRUE(ws_recv_matching(&q[i], "\"t\":\"queue.accepted\"", NULL, msg, sizeof(msg), 6), "q[i] got queue.accepted");
    }

    char mm_code[8] = "";
    for (int i = 0; i < 4; i++) {
        ASSERT_TRUE(ws_recv_matching(&q[i], "\"t\":\"room.state\"", "\"source\":\"matchmaking\"", msg, sizeof(msg), 8),
                    "q[i] got matchmade room.state");
        char ctmp[8];
        ASSERT_TRUE(extract_json_str_field(msg, "code", ctmp, sizeof(ctmp)), "matchmade room code present");
        if (i == 0) snprintf(mm_code, sizeof(mm_code), "%s", ctmp);
        else ASSERT_TRUE(strcmp(mm_code, ctmp) == 0, "all 4 clients in same matchmade room");
    }

    for (int i = 0; i < 4; i++) ws_close(&q[i]);

    /* 16. Verify queue.cancel works */
    TestWsClient qc;
    ASSERT_TRUE(ws_connect(&qc, port, "/ws", NULL, "sp.plain", NULL, 0), "qc connected");
    ASSERT_TRUE(ws_send_text(&qc, "{\"t\":\"hello\",\"playerId\":\"canceller\"}"), "qc hello");
    ASSERT_TRUE(ws_recv_text_expect(&qc, "presence.state", msg, sizeof(msg)), "qc hello.ok");
    ASSERT_TRUE(ws_send_text(&qc, "{\"t\":\"queue.join\",\"difficulties\":[\"abyss\"],\"capacities\":[4]}"),
                "qc queue.join");
    ASSERT_TRUE(ws_recv_matching(&qc, "\"t\":\"queue.joined\"", NULL, msg, sizeof(msg), 6), "qc queue.joined");
    ASSERT_TRUE(ws_send_text(&qc, "{\"t\":\"queue.cancel\"}"), "qc queue.cancel");
    ASSERT_TRUE(ws_recv_matching(&qc, "\"t\":\"queue.cancelled\"", NULL, msg, sizeof(msg), 6), "qc got queue.cancelled");
    ws_close(&qc);

    /* 17. Verify rate limiter enforces burst=40 -> 41st gets RATE */
    TestWsClient rlc;
    ASSERT_TRUE(ws_connect(&rlc, port, "/ws", NULL, "sp.plain", NULL, 0), "rlc connected");
    int rate_err_count = 0;
    for (int i = 0; i < 50; i++) {
        (void)ws_send_text(&rlc, "{\"t\":\"ping\"}");
        if (ws_recv_text_expect(&rlc, "presence.state", msg, sizeof(msg))) {
            if (strstr(msg, "\"t\":\"error\"") != NULL && strstr(msg, "\"code\":\"RATE\"") != NULL) {
                rate_err_count++;
            }
        }
    }
    ASSERT_TRUE(rate_err_count > 0, "rate limiter denied burst > 40 with RATE");
    ws_close(&rlc);

    /* 18. Verify /metrics reflects live traffic */
    char mresp[4096];
    ASSERT_TRUE(http_get(port, "/metrics", mresp, sizeof(mresp)), "GET /metrics post-E2E");
    uint32_t rx_f = 0, tx_f = 0;
    ASSERT_TRUE(extract_json_u32_field(mresp, "rx_frames", &rx_f) && rx_f > 50u,
                "/metrics rx_frames incremented");
    ASSERT_TRUE(extract_json_u32_field(mresp, "tx_frames", &tx_f) && tx_f > 50u,
                "/metrics tx_frames incremented");

    sh_server_stop(srv);
    pthread_join(th, NULL);
    sh_server_destroy(srv);
}

/* =========================================================================
 * Test 4: 1,000+ Message / 64-Client Loopback Throughput & Latency + FD Leak Check
 * ========================================================================= */

static int cmp_i64(const void *a, const void *b) {
    int64_t x = *(const int64_t *)a;
    int64_t y = *(const int64_t *)b;
    return (x > y) - (x < y);
}

static void test_64_client_1000_msg_throughput_and_fd_leaks(void) {
    enum { N_CLIENTS = 64, MSGS_PER_CLIENT = 16, TOTAL_MSGS = N_CLIENTS * MSGS_PER_CLIENT };

    int fds_before = count_open_fds();

    ShServerConfig cfg;
    sh_server_config_default(&cfg);
    cfg.port = 0;
    cfg.bind_loopback = true;
    cfg.max_conns = 1024;
    cfg.disable_rate_limit = true;

    ShServer *srv = sh_server_create(&cfg);
    ASSERT_TRUE(srv != NULL, "perf server created");
    ASSERT_EQ_INT(sh_server_listen(srv), 0, "perf server listening");
    uint16_t port = sh_server_port(srv);

    pthread_t th;
    ASSERT_EQ_INT(pthread_create(&th, NULL, server_thread_fn, srv), 0, "perf thread started");

    TestWsClient *clients = (TestWsClient *)calloc(N_CLIENTS, sizeof(TestWsClient));
    ASSERT_TRUE(clients != NULL, "allocated 64 clients");

    char msg[16384];
    int connected = 0;
    for (int i = 0; i < N_CLIENTS; i++) {
        if (ws_connect(&clients[i], port, "/ws", NULL, "sp.plain", NULL, 0)) {
            char h[96];
            snprintf(h, sizeof(h), "{\"t\":\"hello\",\"playerId\":\"load%d\"}", i);
            if (ws_send_text(&clients[i], h) &&
                ws_recv_text_expect(&clients[i], "presence.state", msg, sizeof(msg)) &&
                strstr(msg, "\"t\":\"welcome\"") != NULL) {
                connected++;
            }
        }
    }
    ASSERT_EQ_INT(connected, N_CLIENTS, "all 64 loopback WS clients connected & welcome");

    int64_t *lat_us = (int64_t *)calloc(TOTAL_MSGS, sizeof(int64_t));
    int ok_msgs = 0;

    int64_t t_start = mono_us();
    int idx = 0;
    for (int round = 0; round < MSGS_PER_CLIENT; round++) {
        for (int c = 0; c < N_CLIENTS; c++) {
            char req[96];
            snprintf(req, sizeof(req), "{\"t\":\"ping\",\"rid\":%d}", idx);
            int64_t t0 = mono_us();
            bool ok = ws_send_text(&clients[c], req) &&
                      ws_recv_text_expect(&clients[c], "presence.state", msg, sizeof(msg)) &&
                      strstr(msg, "\"t\":\"pong\"") != NULL;
            int64_t t1 = mono_us();
            if (ok) {
                lat_us[ok_msgs++] = t1 - t0;
            }
            idx++;
        }
    }
    int64_t t_end = mono_us();

    ASSERT_EQ_INT(ok_msgs, TOTAL_MSGS, "all 1024 masked WS messages round-tripped across 64 clients");

    double elapsed_sec = (double)(t_end - t_start) / 1e6;
    double msg_per_sec = elapsed_sec > 0.0 ? ((double)ok_msgs / elapsed_sec) : 0.0;
    qsort(lat_us, (size_t)ok_msgs, sizeof(int64_t), cmp_i64);
    double avg_us = 0.0;
    for (int i = 0; i < ok_msgs; i++) avg_us += (double)lat_us[i];
    if (ok_msgs > 0) avg_us /= (double)ok_msgs;
    int64_t p50 = ok_msgs > 0 ? lat_us[ok_msgs / 2] : 0;
    int64_t p99 = ok_msgs > 0 ? lat_us[(ok_msgs * 99) / 100] : 0;

    printf("  [BENCH] 64 clients x %d msgs = %d msgs in %.2f ms (%.0f msg/s) | RTT avg=%.1f us p50=%lld us p99=%lld us\n",
           MSGS_PER_CLIENT, ok_msgs, elapsed_sec * 1000.0, msg_per_sec,
           avg_us, (long long)p50, (long long)p99);

    for (int i = 0; i < N_CLIENTS; i++) {
        ws_close(&clients[i]);
    }
    free(lat_us);
    free(clients);

    sh_server_stop(srv);
    pthread_join(th, NULL);
    sh_server_destroy(srv);

    int fds_after = count_open_fds();
    ASSERT_EQ_INT(fds_after, fds_before, "zero file descriptor leaks after 64-client run & shutdown");
}

/* =========================================================================
 * Test 5: Full Zero-Node Live WebSocket Match E2E (30 Hz Reactor + BattlePool)
 * ========================================================================= */

static bool ws_recv_matching(
    TestWsClient *c, const char *needle1, const char *needle2,
    char *out, size_t cap, int max_frames)
{
    for (int i = 0; i < max_frames; i++) {
        uint8_t op = 0;
        size_t len = 0;
        if (!ws_recv_frame(c, &op, out, cap, &len)) return false;
        if (op == SH_WS_OP_PING) {
            (void)ws_send_frame(c, SH_WS_OP_PONG, out, len);
            continue;
        }
        if (op != SH_WS_OP_TEXT) continue;
        if (needle1 && strstr(out, needle1) == NULL) continue;
        if (needle2 && strstr(out, needle2) == NULL) continue;
        return true;
    }
    return false;
}

static void run_live_zero_node_match_e2e(const char *data_dir, const char *label) {
    int fds_before = count_open_fds();
    bool expect_data = (data_dir != NULL && data_dir[0] != '\0');

    ShServerConfig cfg;
    sh_server_config_default(&cfg);
    cfg.port = 0;
    cfg.bind_loopback = true;
    cfg.data_dir = data_dir;
    cfg.worker_threads = 2;
    cfg.max_conns = 256;
    cfg.match_tick_ms = 10;

    ShServer *srv = sh_server_create(&cfg);
    ASSERT_TRUE(srv != NULL, "live match server created");
    if (!srv) return;
    ASSERT_EQ_INT(sh_server_listen(srv), 0, "live match server listening");
    uint16_t port = sh_server_port(srv);

    pthread_t th;
    ASSERT_EQ_INT(pthread_create(&th, NULL, server_thread_fn, srv), 0, "live match thread started");

    /* 1. Verify /healthz & /metrics expose game data & active_matches before match */
    char http_buf[4096];
    ASSERT_TRUE(http_get(port, "/healthz", http_buf, sizeof(http_buf)), "GET /healthz pre-match");
    ASSERT_STR_CONTAINS(http_buf, "\"active_matches\":0", "/healthz active_matches:0 pre-match");
    ASSERT_STR_CONTAINS(http_buf, expect_data ? "\"data_loaded\":true" : "\"data_loaded\":false",
                        "/healthz data_loaded matches config");
    uint32_t st_cnt = 0, ch_cnt = 0;
    ASSERT_TRUE(extract_json_u32_field(http_buf, "stages", &st_cnt) &&
                (expect_data ? (st_cnt >= 13u) : (st_cnt == 1u)),
                "/healthz stages count valid");
    ASSERT_TRUE(extract_json_u32_field(http_buf, "chess", &ch_cnt) &&
                (expect_data ? (ch_cnt >= 100u) : (ch_cnt == 12u)),
                "/healthz chess count valid");

    ASSERT_TRUE(http_get(port, "/metrics", http_buf, sizeof(http_buf)), "GET /metrics pre-match");
    ASSERT_STR_CONTAINS(http_buf, "\"active_matches\":0", "/metrics active_matches:0");
    ASSERT_STR_CONTAINS(http_buf, "\"stages\":", "/metrics has stages");
    ASSERT_STR_CONTAINS(http_buf, "\"chess\":", "/metrics has chess");

    /* 2. Connect real masked WS client -> hello -> room.create (coop) -> room.addBot */
    TestWsClient c1;
    char msg[65536];
    ASSERT_TRUE(ws_connect(&c1, port, "/ws", NULL, "sp.plain", NULL, 0), "live match WS connected");

    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"hello\",\"playerId\":\"hero1\",\"name\":\"HeroOne\",\"rid\":100}"),
                "send hello");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"welcome\"", "\"rid\":100", msg, sizeof(msg), 16),
                "recv welcome");

    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.create\",\"mode\":\"coop\",\"difficulty\":\"normal\",\"capacity\":4}"),
                "send room.create coop");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"room.state\"", "\"inMatch\":false", msg, sizeof(msg), 16),
                "recv room.state pre-start");

    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.addBot\",\"name\":\"AlphaBot\"}"), "send room.addBot");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"room.state\"", "\"isBot\":true", msg, sizeof(msg), 16),
                "recv room.state with bot");

    /* 3. room.start -> assert room.state(inMatch:true), ok, initial m.public & m.private */
    ASSERT_TRUE(ws_send_text(&c1,
        "{\"t\":\"room.start\",\"maxRounds\":1,\"bossRound\":0,\"resultMs\":150,\"rid\":101}"),
        "send room.start");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"room.state\"", "\"inMatch\":true", msg, sizeof(msg), 16),
                "recv room.state inMatch:true");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":101", msg, sizeof(msg), 16),
                "recv room.start ok");
    ASSERT_STR_CONTAINS(msg, "\"matchId\":", "room.start ok includes matchId");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"m.public\"", "\"phase\":\"INFO_CHECK\"", msg, sizeof(msg), 16),
                "recv initial m.public INFO_CHECK");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"m.private\"", "\"seat\":0", msg, sizeof(msg), 16),
                "recv initial m.private seat 0");

    /* Verify /healthz shows active_matches: 1 while live match is running */
    ASSERT_TRUE(http_get(port, "/healthz", http_buf, sizeof(http_buf)), "GET /healthz during match");
    ASSERT_STR_CONTAINS(http_buf, "\"active_matches\":1", "/healthz active_matches:1 during match");

    /* 4. Draft: g.pickBand -> official data skips R1 SP_DRAFT (choices.json spRounds=[3,6,9,11]) -> PREP */
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"g.pickBand\",\"band\":0,\"rid\":102}"), "send g.pickBand");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":102", msg, sizeof(msg), 32),
                "recv g.pickBand ok");
    if (!expect_data) {
        ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"m.public\"", "\"phase\":\"SP_DRAFT\"", msg, sizeof(msg), 64),
                    "30 Hz tick advanced match to SP_DRAFT");
        ASSERT_TRUE(strstr(msg, "\"sp\":{") != NULL && strstr(msg, "\"id\":\"sp_0\"") == NULL &&
                    strstr(msg, "\"family\":\"standard\"") == NULL && strstr(msg, "\"cards\":[{\"idx\":0") != NULL,
                    "SP_DRAFT emits real official cards instead of placeholder sp_0..sp_3");

        ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"g.pickSp\",\"sp\":0,\"rid\":103}"), "send g.pickSp");
        ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":103", msg, sizeof(msg), 32),
                    "recv g.pickSp ok");
    }
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"m.public\"", "\"phase\":\"PREP\"", msg, sizeof(msg), 64),
                "30 Hz tick advanced match to PREP");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"m.private\"", "\"shop\":", msg, sizeof(msg), 32),
                "recv PREP m.private with shop");
    if (expect_data) {
        ASSERT_TRUE(strstr(msg, "\"itemId\":\"item_") == NULL,
                    "real data_dir uses official item IDs in shop instead of synthetic item_N");
    }

    /* 5. Prep commands: g.lock -> g.buy -> g.place -> g.speed -> g.ready */
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"g.lock\",\"slot\":1,\"locked\":true,\"rid\":104}"),
                "send g.lock");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":104", msg, sizeof(msg), 32),
                "recv g.lock ok");

    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"g.buy\",\"slot\":0,\"rid\":105}"), "send g.buy slot 0");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":105", msg, sizeof(msg), 32),
                "recv g.buy ok");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"m.private\"", "\"kind\":\"chess\"", msg, sizeof(msg), 32),
                "recv m.private with purchased chess unit in hand");

    uint32_t unit_uid = 0;
    const char *hand_p = strstr(msg, "\"hand\":[");
    if (hand_p != NULL) {
        const char *scan = hand_p;
        const char *hand_end = strstr(hand_p, "],\"temp\":");
        while (scan && (!hand_end || scan < hand_end)) {
            const char *obj = strstr(scan, "{\"uid\":");
            if (!obj || (hand_end && obj >= hand_end)) break;
            const char *kind_p = strstr(obj, "\"kind\":\"chess\"");
            const char *next_obj = strstr(obj + 7, "{\"uid\":");
            if (kind_p && (!next_obj || kind_p < next_obj) && (!hand_end || kind_p < hand_end)) {
                (void)extract_json_u32_field(obj, "uid", &unit_uid);
                break;
            }
            scan = obj + 7;
        }
    }
    ASSERT_TRUE(unit_uid > 0u, "extracted purchased chess unit uid from m.private hand");

    char place_cmd[128];
    snprintf(place_cmd, sizeof(place_cmd),
             "{\"t\":\"g.place\",\"uid\":%u,\"r\":10,\"c\":4,\"dir\":1,\"rid\":106}", unit_uid);
    ASSERT_TRUE(ws_send_text(&c1, place_cmd), "send g.place");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":106", msg, sizeof(msg), 32),
                "recv g.place ok");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"m.private\"", "\"board\":[{\"uid\":", msg, sizeof(msg), 32),
                "recv m.private with placed unit on board");

    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"g.speed\",\"speed\":4,\"rid\":107}"), "send g.speed 4x");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":107", msg, sizeof(msg), 32),
                "recv g.speed ok");

    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"g.ready\",\"rid\":108}"), "send g.ready");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":108", msg, sizeof(msg), 32),
                "recv g.ready ok");

    /* 6. Wait on live 30 Hz ticks during COMBAT -> collect b.snap, b.sync, m.result, room.state(inMatch:false) */
    int snap_cnt = 0;
    int sync_cnt = 0;
    bool got_combat_phase = false;
    bool got_result = false;
    bool got_post_room_state = false;

    int64_t deadline_us = mono_us() + 25000000LL; /* 25s safety budget */
    while (mono_us() < deadline_us && !(got_result && got_post_room_state)) {
        uint8_t op = 0;
        size_t len = 0;
        errno = 0;
        if (!ws_recv_frame(&c1, &op, msg, sizeof(msg), &len)) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
            break;
        }
        if (op == SH_WS_OP_PING) {
            (void)ws_send_frame(&c1, SH_WS_OP_PONG, msg, len);
            continue;
        }
        if (op != SH_WS_OP_TEXT) continue;
        if (strstr(msg, "\"t\":\"b.snap\"") != NULL) {
            snap_cnt++;
        } else if (strstr(msg, "\"t\":\"b.sync\"") != NULL) {
            sync_cnt++;
        } else if (strstr(msg, "\"t\":\"m.public\"") != NULL &&
                   strstr(msg, "\"phase\":\"COMBAT\"") != NULL) {
            got_combat_phase = true;
        } else if (strstr(msg, "\"t\":\"m.result\"") != NULL) {
            got_result = true;
            if (deadline_us < mono_us() + 2000000LL) {
                deadline_us = mono_us() + 2000000LL;
            }
        } else if (strstr(msg, "\"t\":\"room.state\"") != NULL &&
                   strstr(msg, "\"inMatch\":false") != NULL) {
            got_post_room_state = true;
        }
    }

    printf("  [LIVE-E2E:%s] stages=%u chess=%u | combat=%s b.snap=%d b.sync=%d m.result=%s post_room=%s\n",
           label, (unsigned)st_cnt, (unsigned)ch_cnt,
           got_combat_phase ? "yes" : "no", snap_cnt, sync_cnt,
           got_result ? "yes" : "no", got_post_room_state ? "yes" : "no");

    ASSERT_TRUE(got_combat_phase, "received m.public phase COMBAT");
    ASSERT_TRUE(snap_cnt > 0, "received live b.snap frames over TCP WebSocket during COMBAT");
    ASSERT_TRUE(sync_cnt > 0, "received live b.sync frames over TCP WebSocket during COMBAT");
    ASSERT_TRUE(got_result, "match completed cleanly and emitted m.result");
    ASSERT_TRUE(got_post_room_state, "post-match room.state broadcast with inMatch:false");

    /* 7. Verify /healthz shows active_matches back to 0 after match ended */
    ASSERT_TRUE(http_get(port, "/healthz", http_buf, sizeof(http_buf)), "GET /healthz post-match");
    ASSERT_STR_CONTAINS(http_buf, "\"active_matches\":0", "/healthz active_matches:0 post-match");

    ws_close(&c1);

    sh_server_stop(srv);
    pthread_join(th, NULL);
    sh_server_destroy(srv);

    int fds_after = count_open_fds();
    ASSERT_EQ_INT(fds_after, fds_before, "zero file descriptor leaks after live match E2E & shutdown");
}

/* =========================================================================
 * Test 6: Real-Browser HTTP Routes, Security Headers, Media, Sim & Roles
 * ========================================================================= */

static void write_test_file(const char *path, const char *content) {
    FILE *f = fopen(path, "wb");
    if (f) {
        fputs(content, f);
        fclose(f);
    }
}

static void test_browser_http_routes_and_roles(void) {
    char repo_tpl[] = "/tmp/sh_srv_repo_XXXXXX";
    char *repo_dir = mkdtemp(repo_tpl);
    ASSERT_TRUE(repo_dir != NULL, "created temp repo dir");
    if (!repo_dir) return;

    char p[512];
    snprintf(p, sizeof(p), "%s/public", repo_dir);                    mkdir(p, 0755);
    snprintf(p, sizeof(p), "%s/public/assets", repo_dir);             mkdir(p, 0755);
    snprintf(p, sizeof(p), "%s/public/assets/audio", repo_dir);       mkdir(p, 0755);
    snprintf(p, sizeof(p), "%s/public/assets/audio/bgm", repo_dir);   mkdir(p, 0755);
    snprintf(p, sizeof(p), "%s/public/fonts", repo_dir);              mkdir(p, 0755);
    snprintf(p, sizeof(p), "%s/data", repo_dir);                      mkdir(p, 0755);
    snprintf(p, sizeof(p), "%s/shared", repo_dir);                    mkdir(p, 0755);
    snprintf(p, sizeof(p), "%s/server", repo_dir);                    mkdir(p, 0755);
    snprintf(p, sizeof(p), "%s/server/sim", repo_dir);                mkdir(p, 0755);

    snprintf(p, sizeof(p), "%s/CHANGELOG.md", repo_dir);
    write_test_file(p, "# Changelog\n- v0.4.0\n");
    snprintf(p, sizeof(p), "%s/public/index.html", repo_dir);
    write_test_file(p, "<!doctype html><title>SP</title>");
    snprintf(p, sizeof(p), "%s/public/assets/unit.atlas", repo_dir);
    write_test_file(p, "atlas-data-0123456789");
    snprintf(p, sizeof(p), "%s/public/assets/audio/bgm/theme.ogg", repo_dir);
    write_test_file(p, "OggS-fake-audio-payload");
    snprintf(p, sizeof(p), "%s/public/fonts/ui.woff2", repo_dir);
    write_test_file(p, "wOF2-font");
    snprintf(p, sizeof(p), "%s/data/custom.json", repo_dir);
    write_test_file(p, "{\"custom\":true}");
    snprintf(p, sizeof(p), "%s/shared/constants.js", repo_dir);
    write_test_file(p, "export const ROWS = 19;\n");
    snprintf(p, sizeof(p), "%s/server/sim/simdata.js", repo_dir);
    write_test_file(p, "export function getSimData() { return {}; }\n");
    snprintf(p, sizeof(p), "%s/server/sim/nodedata.js", repo_dir);
    write_test_file(p, "export const SECRET = 1;\n");
    snprintf(p, sizeof(p), "%s/server/sim/secret.json", repo_dir);
    write_test_file(p, "{\"secret\":true}");

    ShServerConfig cfg;
    sh_server_config_default(&cfg);
    cfg.port = 0;
    cfg.bind_loopback = true;
    cfg.repo_dir = repo_dir;
    cfg.max_conns = 256;

    ShServer *srv = sh_server_create(&cfg);
    ASSERT_TRUE(srv != NULL, "browser HTTP server created via repo_dir");
    ASSERT_EQ_INT(sh_server_listen(srv), 0, "browser HTTP server listening");
    uint16_t port = sh_server_port(srv);

    pthread_t th;
    ASSERT_EQ_INT(pthread_create(&th, NULL, server_thread_fn, srv), 0, "browser HTTP thread started");

    char resp[8192];

    /* /client-build */
    ASSERT_TRUE(http_get(port, "/client-build", resp, sizeof(resp)), "GET /client-build");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "/client-build 200");
    ASSERT_STR_CONTAINS(resp, "Cache-Control: no-store", "/client-build no-store");
    ASSERT_STR_CONTAINS(resp, "X-Content-Type-Options: nosniff", "/client-build nosniff");
    ASSERT_STR_CONTAINS(resp, "Referrer-Policy: same-origin", "/client-build referrer-policy");
    ASSERT_STR_CONTAINS(resp, "{\"build\":\"stronghold-c1\"}", "/client-build body");

    /* /code-source.json */
    ASSERT_TRUE(http_get(port, "/code-source.json", resp, sizeof(resp)), "GET /code-source.json");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "/code-source.json 200");
    ASSERT_STR_CONTAINS(resp, "Cache-Control: no-store", "/code-source.json no-store");
    ASSERT_STR_CONTAINS(resp, "\r\n\r\nnull", "/code-source.json null body");

    /* GET & HEAD /healthz */
    char hget[4096], hhead[4096];
    ASSERT_TRUE(http_get(port, "/healthz", hget, sizeof(hget)), "GET /healthz");
    ASSERT_STR_CONTAINS(hget, "HTTP/1.1 200 OK", "GET /healthz 200");
    ASSERT_STR_CONTAINS(hget, "Cache-Control: no-store", "GET /healthz no-store");
    ASSERT_STR_CONTAINS(hget, "\"version\":1", "GET /healthz version:1");
    ASSERT_STR_CONTAINS(hget, "\"app\":\"0.4.1\"", "GET /healthz app:0.4.1");
    ASSERT_STR_CONTAINS(hget, "\"uptimeSec\":", "GET /healthz uptimeSec");
    ASSERT_STR_CONTAINS(hget, "\"build\":\"stronghold-c1\"", "GET /healthz build");

    ASSERT_TRUE(http_head(port, "/healthz", hhead, sizeof(hhead)), "HEAD /healthz");
    ASSERT_STR_CONTAINS(hhead, "HTTP/1.1 200 OK", "HEAD /healthz 200");
    ASSERT_STR_CONTAINS(hhead, "Content-Length: ", "HEAD /healthz has Content-Length");
    const char *head_body = strstr(hhead, "\r\n\r\n");
    ASSERT_TRUE(head_body != NULL && head_body[4] == '\0', "HEAD /healthz has empty body");

    /* /packs/index.json & /plugins/index.json */
    ASSERT_TRUE(http_get(port, "/packs/index.json", resp, sizeof(resp)), "GET /packs/index.json");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "/packs/index.json 200");
    ASSERT_STR_CONTAINS(resp, "{\"version\":1,\"app\":\"0.4.1\",\"packs\":[]}", "/packs/index.json body");

    ASSERT_TRUE(http_get(port, "/plugins/index.json", resp, sizeof(resp)), "GET /plugins/index.json");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "/plugins/index.json 200");
    ASSERT_STR_CONTAINS(resp, "\"version\":2", "/plugins/index.json version 2");
    ASSERT_STR_CONTAINS(resp, "\"vanilla\":\"",
                        "/plugins/index.json vanilla hash");

    /* /data.js shim */
    ASSERT_TRUE(http_get(port, "/data.js", resp, sizeof(resp)), "GET /data.js");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "/data.js 200");
    ASSERT_STR_CONTAINS(resp, "text/javascript; charset=utf-8", "/data.js MIME");
    ASSERT_STR_CONTAINS(resp, "import { getSimData } from './sim/simdata.js';", "/data.js import");

    /* /CHANGELOG.md */
    ASSERT_TRUE(http_get(port, "/CHANGELOG.md", resp, sizeof(resp)), "GET /CHANGELOG.md");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "/CHANGELOG.md 200");
    ASSERT_STR_CONTAINS(resp, "# Changelog", "/CHANGELOG.md body");

    /* /data/ fallbacks & disk file */
    ASSERT_TRUE(http_get(port, "/data/local-assets.json", resp, sizeof(resp)), "GET /data/local-assets.json");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "/data/local-assets.json 200 fallback");
    ASSERT_STR_CONTAINS(resp, "{\"version\":1,\"source\":\"none\",\"count\":0,\"groups\":{}}",
                        "/data/local-assets.json fallback body");

    ASSERT_TRUE(http_get(port, "/data/local-fx.json", resp, sizeof(resp)), "GET /data/local-fx.json");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "/data/local-fx.json 200 fallback");
    ASSERT_TRUE(http_get(port, "/data/local-fx-collab.json", resp, sizeof(resp)), "GET /data/local-fx-collab.json");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "/data/local-fx-collab.json 200 fallback");
    ASSERT_TRUE(http_get(port, "/data/custom.json", resp, sizeof(resp)), "GET /data/custom.json");
    ASSERT_STR_CONTAINS(resp, "{\"custom\":true}", "/data/custom.json served from disk");

    /* /shared/ & /sim/ (including nodedata.js strict 404) */
    ASSERT_TRUE(http_get(port, "/shared/constants.js", resp, sizeof(resp)), "GET /shared/constants.js");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "/shared/constants.js 200");
    ASSERT_STR_CONTAINS(resp, "text/javascript; charset=utf-8", "/shared/constants.js MIME");
    ASSERT_STR_CONTAINS(resp, "ROWS = 19", "/shared/constants.js body");

    ASSERT_TRUE(http_get(port, "/sim/simdata.js", resp, sizeof(resp)), "GET /sim/simdata.js");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "/sim/simdata.js 200");
    ASSERT_STR_CONTAINS(resp, "getSimData", "/sim/simdata.js body");

    ASSERT_TRUE(http_get(port, "/sim/nodedata.js", resp, sizeof(resp)), "GET /sim/nodedata.js");
    ASSERT_STR_CONTAINS(resp, "404 Not Found", "/sim/nodedata.js denied 404");
    ASSERT_TRUE(http_get(port, "/sim/NodeData.JS", resp, sizeof(resp)), "GET /sim/NodeData.JS");
    ASSERT_STR_CONTAINS(resp, "404 Not Found", "/sim/NodeData.JS case-insensitive denied 404");
    ASSERT_TRUE(http_get(port, "/sim/secret.json", resp, sizeof(resp)), "GET /sim/secret.json");
    ASSERT_STR_CONTAINS(resp, "404 Not Found", "/sim non-js denied 404");

    /* /media/ with ~<16-hex>/ cache bust and extension probing */
    ASSERT_TRUE(http_get(port, "/media/~0123456789abcdef/bgm/theme", resp, sizeof(resp)), "GET /media/ cache-bust");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "/media/ resolved .ogg");
    ASSERT_STR_CONTAINS(resp, "audio/ogg", "/media/ audio/ogg MIME");
    ASSERT_STR_CONTAINS(resp, "OggS-fake-audio-payload", "/media/ body");

    /* /assets/~<16-hex>/ and /fonts/~<16-hex>/ + Range request */
    ASSERT_TRUE(http_get(port, "/assets/~fedcba9876543210/unit.atlas?v=2", resp, sizeof(resp)), "GET /assets/ cache-bust");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "/assets/ 200");
    ASSERT_STR_CONTAINS(resp, "text/plain; charset=utf-8", ".atlas MIME");
    ASSERT_STR_CONTAINS(resp, "atlas-data-0123456789", "/assets/ body");

    ASSERT_TRUE(http_get(port, "/fonts/~0011223344556677/ui.woff2", resp, sizeof(resp)), "GET /fonts/ cache-bust");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "/fonts/ 200");
    ASSERT_STR_CONTAINS(resp, "font/woff2", ".woff2 MIME");

    ASSERT_TRUE(http_raw_req(port,
        "GET /assets/unit.atlas HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Range: bytes=0-9\r\n"
        "Connection: close\r\n\r\n", resp, sizeof(resp)), "Range GET /assets/unit.atlas");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 206 Partial Content", "Range returns 206");
    ASSERT_STR_CONTAINS(resp, "Content-Range: bytes 0-9/21", "Range Content-Range exact");
    ASSERT_STR_CONTAINS(resp, "\r\n\r\natlas-data", "Range exact 10 bytes");

    /* POST /api/identity: same-origin 200 with signed sp_id cookie, cross-origin 403, oversized 413 */
    ASSERT_TRUE(http_raw_req(port,
        "POST /api/identity HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Origin: http://localhost\r\n"
        "Sec-Fetch-Site: same-origin\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: 21\r\n"
        "Connection: close\r\n\r\n"
        "{\"playerId\":\"hero99\"}", resp, sizeof(resp)), "POST /api/identity same-origin");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "POST /api/identity 200 OK");
    ASSERT_STR_CONTAINS(resp, "Set-Cookie: sp_id=id1.", "POST /api/identity sets signed sp_id cookie");
    ASSERT_STR_CONTAINS(resp, "\"ok\":true", "POST /api/identity JSON ok:true");
    ASSERT_STR_CONTAINS(resp, "Cache-Control: no-store", "POST /api/identity no-store");
    ASSERT_STR_CONTAINS(resp, "X-Content-Type-Options: nosniff", "POST /api/identity nosniff");

    ASSERT_TRUE(http_raw_req(port,
        "POST /api/identity HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Origin: https://evil.example\r\n"
        "Content-Length: 2\r\n"
        "Connection: close\r\n\r\n{}", resp, sizeof(resp)), "POST /api/identity cross-origin");
    ASSERT_STR_CONTAINS(resp, "403 Forbidden", "POST /api/identity cross-origin blocked 403");

    ASSERT_TRUE(http_raw_req(port,
        "POST /api/identity HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Content-Length: 2048\r\n"
        "Connection: close\r\n\r\n{}", resp, sizeof(resp)), "POST /api/identity > 1024 B");
    ASSERT_STR_CONTAINS(resp, "413 Payload Too Large", "POST /api/identity > 1024 B rejected 413");

    /* /studio 404 and URL > 4096 -> 414 */
    ASSERT_TRUE(http_get(port, "/studio", resp, sizeof(resp)), "GET /studio");
    ASSERT_STR_CONTAINS(resp, "404 Not Found", "/studio returns 404");

    char long_url[4200];
    long_url[0] = '/';
    memset(long_url + 1, 'a', 4120);
    long_url[4121] = '\0';
    ASSERT_TRUE(http_get(port, long_url, resp, sizeof(resp)), "GET URL > 4096");
    ASSERT_STR_CONTAINS(resp, "414 URI Too Long", "URL > 4096 rejected with 414");

    sh_server_stop(srv);
    pthread_join(th, NULL);
    sh_server_destroy(srv);

    /* Cluster role check: SH_ROLE_INGRESS returns 404 on unauthenticated /healthz & browser routes */
    ShServerConfig icfg;
    sh_server_config_default(&icfg);
    icfg.port = 0;
    icfg.bind_loopback = true;
    icfg.repo_dir = repo_dir;
    icfg.role = SH_ROLE_INGRESS;
    icfg.max_conns = 64;

    ShServer *isrv = sh_server_create(&icfg);
    ASSERT_TRUE(isrv != NULL, "ingress role server created");
    ASSERT_EQ_INT(sh_server_listen(isrv), 0, "ingress role server listening");
    uint16_t iport = sh_server_port(isrv);

    pthread_t ith;
    ASSERT_EQ_INT(pthread_create(&ith, NULL, server_thread_fn, isrv), 0, "ingress thread started");

    ASSERT_TRUE(http_get(iport, "/healthz", resp, sizeof(resp)), "ingress GET /healthz");
    ASSERT_STR_CONTAINS(resp, "404 Not Found", "ingress /healthz returns 404 by default");
    ASSERT_TRUE(http_get(iport, "/client-build", resp, sizeof(resp)), "ingress GET /client-build");
    ASSERT_STR_CONTAINS(resp, "404 Not Found", "ingress /client-build returns 404");
    ASSERT_TRUE(http_get(iport, "/", resp, sizeof(resp)), "ingress GET /");
    ASSERT_STR_CONTAINS(resp, "404 Not Found", "ingress / returns 404");

    sh_server_stop(isrv);
    pthread_join(ith, NULL);
    sh_server_destroy(isrv);

    /* Cleanup temp repo tree */
    snprintf(p, sizeof(p), "%s/CHANGELOG.md", repo_dir);                      unlink(p);
    snprintf(p, sizeof(p), "%s/public/index.html", repo_dir);                 unlink(p);
    snprintf(p, sizeof(p), "%s/public/assets/unit.atlas", repo_dir);          unlink(p);
    snprintf(p, sizeof(p), "%s/public/assets/audio/bgm/theme.ogg", repo_dir); unlink(p);
    snprintf(p, sizeof(p), "%s/public/fonts/ui.woff2", repo_dir);             unlink(p);
    snprintf(p, sizeof(p), "%s/data/custom.json", repo_dir);                  unlink(p);
    snprintf(p, sizeof(p), "%s/shared/constants.js", repo_dir);               unlink(p);
    snprintf(p, sizeof(p), "%s/server/sim/simdata.js", repo_dir);             unlink(p);
    snprintf(p, sizeof(p), "%s/server/sim/nodedata.js", repo_dir);            unlink(p);
    snprintf(p, sizeof(p), "%s/server/sim/secret.json", repo_dir);            unlink(p);
    snprintf(p, sizeof(p), "%s/public/assets/audio/bgm", repo_dir);           rmdir(p);
    snprintf(p, sizeof(p), "%s/public/assets/audio", repo_dir);               rmdir(p);
    snprintf(p, sizeof(p), "%s/public/assets", repo_dir);                     rmdir(p);
    snprintf(p, sizeof(p), "%s/public/fonts", repo_dir);                      rmdir(p);
    snprintf(p, sizeof(p), "%s/public", repo_dir);                            rmdir(p);
    snprintf(p, sizeof(p), "%s/data", repo_dir);                              rmdir(p);
    snprintf(p, sizeof(p), "%s/shared", repo_dir);                            rmdir(p);
    snprintf(p, sizeof(p), "%s/server/sim", repo_dir);                        rmdir(p);
    snprintf(p, sizeof(p), "%s/server", repo_dir);                            rmdir(p);
    rmdir(repo_dir);
}

/* =========================================================================
 * Test 7: Real-Browser WS Boot Protocol (welcome, presence, boot ok, net.q)
 * ========================================================================= */

static void test_browser_ws_boot_protocol(void) {
    ShServerConfig cfg;
    sh_server_config_default(&cfg);
    cfg.port = 0;
    cfg.bind_loopback = true;
    cfg.max_conns = 128;
    cfg.disable_rate_limit = true;

    ShServer *srv = sh_server_create(&cfg);
    ASSERT_TRUE(srv != NULL, "boot-proto server created");
    ASSERT_EQ_INT(sh_server_listen(srv), 0, "boot-proto server listening");
    uint16_t port = sh_server_port(srv);

    pthread_t th;
    ASSERT_EQ_INT(pthread_create(&th, NULL, server_thread_fn, srv), 0, "boot-proto thread started");

    TestWsClient c;
    char hdr[1024];
    char msg[16384];
    ASSERT_TRUE(ws_connect(&c, port, "/ws", NULL, "sp.plain, sp.lanes1.boot1.0.0", hdr, sizeof(hdr)),
                "browser boot WS connected");
    ASSERT_STR_CONTAINS(hdr, "Sec-WebSocket-Protocol: sp.plain", "boot echoed sp.plain");

    /* hello with stateDelta: 1 -> welcome + immediate presence.state */
    ASSERT_TRUE(ws_send_text(&c, "{\"t\":\"hello\",\"rid\":11,\"playerId\":\"browser1\",\"name\":\"BrowserOne\",\"stateDelta\":1}"),
                "send browser hello");

    uint8_t op = 0;
    size_t rlen = 0;
    ASSERT_TRUE(ws_recv_frame(&c, &op, msg, sizeof(msg), &rlen) && op == SH_WS_OP_TEXT, "recv welcome frame 1");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"welcome\"", "welcome type");
    ASSERT_STR_CONTAINS(msg, "\"rid\":11", "welcome rid");
    ASSERT_STR_CONTAINS(msg, "\"playerId\":\"browser1\"", "welcome playerId");
    ASSERT_STR_CONTAINS(msg, "\"name\":\"BrowserOne\"", "welcome name");
    ASSERT_STR_CONTAINS(msg, "\"version\":1", "welcome version:1");
    ASSERT_STR_CONTAINS(msg, "\"resumed\":false", "welcome resumed:false");
    ASSERT_STR_CONTAINS(msg, "\"diyKitted\":[", "welcome diyKitted array");
    ASSERT_STR_CONTAINS(msg, "\"char_600_cpione\"", "welcome diyKitted has reserve char_600_cpione");
    ASSERT_STR_CONTAINS(msg, "\"char_1035_wisdel\"", "welcome diyKitted has 6-star char_1035_wisdel");
    ASSERT_STR_CONTAINS(msg, "\"content\":{\"vanilla\":\"", "welcome content.vanilla");
    ASSERT_STR_CONTAINS(msg, "\"queueRules\":[\"standard\",\"experimental\",\"custom\"]", "welcome queueRules");

    char tok[64];
    ASSERT_TRUE(extract_json_str_field(msg, "token", tok, sizeof(tok)) && strlen(tok) == 32u,
                "welcome token is 32 hex chars");

    /* Next frames MUST include immediate presence.state (after optional id.token) */
    ASSERT_TRUE(ws_recv_matching(&c, "\"t\":\"presence.state\"", NULL, msg, sizeof(msg), 6), "immediate presence.state after welcome");

    /* Auto-sent browser boot messages */
    static const char *const boot_payloads[] = {
        "{\"t\":\"room.loadout\",\"entries\":{},\"rid\":%d}",
        "{\"t\":\"room.ownership\",\"notOwned\":[],\"rid\":%d}",
        "{\"t\":\"room.diy\",\"picks\":{},\"rid\":%d}",
        "{\"t\":\"room.skins\",\"choices\":{},\"rid\":%d}",
        "{\"t\":\"room.card\",\"rid\":%d}",
        "{\"t\":\"room.trophies\",\"rid\":%d}",
        "{\"t\":\"room.contentReady\",\"rid\":%d}",
        "{\"t\":\"room.consent\",\"rid\":%d}"
    };
    for (size_t i = 0; i < sizeof(boot_payloads) / sizeof(boot_payloads[0]); i++) {
        char req[128];
        int rid = 20 + (int)i;
        snprintf(req, sizeof(req), boot_payloads[i], rid);
        ASSERT_TRUE(ws_send_text(&c, req), "send browser boot msg");
        ASSERT_TRUE(ws_recv_text_expect(&c, "presence.state", msg, sizeof(msg)), "recv boot ok");
        char exp_rid[32];
        snprintf(exp_rid, sizeof(exp_rid), "\"rid\":%d", rid);
        ASSERT_STR_CONTAINS(msg, "\"t\":\"ok\"", "boot msg returned ok");
        ASSERT_STR_CONTAINS(msg, exp_rid, "boot msg echoed rid");
    }

    /* rc.verify returns {"t":"ok","rid":...,"valid":[0|1,...]} in input order */
    ASSERT_TRUE(ws_send_text(&c, "{\"t\":\"rc.verify\",\"rid\":40,\"codes\":[\"abc\"]}"), "send rc.verify");
    ASSERT_TRUE(ws_recv_text_expect(&c, "presence.state", msg, sizeof(msg)), "recv rc.verify ok");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"ok\"", "rc.verify ok");
    ASSERT_STR_CONTAINS(msg, "\"rid\":40", "rc.verify rid");
    ASSERT_STR_CONTAINS(msg, "\"valid\":[0]", "rc.verify valid:[0]");

    /* net.q MUST be silently ignored (no reply, no error) -> followed by ping -> next frame is pong */
    ASSERT_TRUE(ws_send_text(&c, "{\"t\":\"net.q\",\"rtt\":18,\"loss\":0}"), "send net.q");
    ASSERT_TRUE(ws_send_text(&c, "{\"t\":\"ping\",\"rid\":55,\"c\":123456}"), "send ping after net.q");
    ASSERT_TRUE(ws_recv_text_expect(&c, "presence.state", msg, sizeof(msg)), "recv pong directly");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"pong\"", "net.q produced zero reply; received pong");
    ASSERT_STR_CONTAINS(msg, "\"rid\":55", "pong echoed rid");
    ASSERT_STR_CONTAINS(msg, "\"c\":123456", "pong echoed c");
    ASSERT_STR_CONTAINS(msg, "\"s\":", "pong included s");

    ws_close(&c);

    sh_server_stop(srv);
    pthread_join(th, NULL);
    sh_server_destroy(srv);
}

/* =========================================================================
 * Test 8: RFC 7692 permessage-deflate Unit + Live TCP C2S & S2C E2E
 * ========================================================================= */

static void test_rfc7692_permessage_deflate(void) {
    ASSERT_TRUE(sh_deflate_available(), "libz.so.1 dynamically loaded via dlopen");
    if (!sh_deflate_available()) return;

    /* 1. Negotiation unit tests */
    ShWsDeflateOffer off;
    char resp_hdr[256];
    ASSERT_TRUE(sh_ws_deflate_negotiate("permessage-deflate; client_max_window_bits", true, &off, resp_hdr, sizeof(resp_hdr)),
                "negotiated standard browser permessage-deflate offer");
    ASSERT_TRUE(off.negotiated && off.server_no_context_takeover && off.client_no_context_takeover,
                "stateless takeover flags enabled");
    ASSERT_STR_CONTAINS(resp_hdr, "permessage-deflate", "resp_hdr has permessage-deflate");
    ASSERT_STR_CONTAINS(resp_hdr, "server_no_context_takeover", "resp_hdr has server_no_context_takeover");
    ASSERT_STR_CONTAINS(resp_hdr, "client_no_context_takeover", "resp_hdr has client_no_context_takeover");
    ASSERT_TRUE(strstr(resp_hdr, "client_max_window_bits") == NULL,
                "NEVER echoes valueless client_max_window_bits");

    ASSERT_TRUE(sh_ws_deflate_negotiate("permessage-deflate; server_max_window_bits=12", true, &off, resp_hdr, sizeof(resp_hdr)),
                "negotiated server_max_window_bits=12");
    ASSERT_EQ_INT(off.server_max_window_bits, 12, "server_max_window_bits parsed as 12");
    ASSERT_STR_CONTAINS(resp_hdr, "server_max_window_bits=12", "echoed server_max_window_bits=12");

    ASSERT_TRUE(!sh_ws_deflate_negotiate("permessage-deflate; client_max_window_bits", false, &off, resp_hdr, sizeof(resp_hdr)),
                "declined when server_enabled=false");

    /* 2. Compress / decompress unit round-trip + 64 KiB bomb rejection */
    ShWsDeflateCtx *u_ctx = sh_ws_deflate_create(NULL);
    ASSERT_TRUE(u_ctx != NULL, "created stateless ShWsDeflateCtx");
    const char *sample = "{\"t\":\"m.public\",\"phase\":\"PREP\",\"players\":[{\"hp\":100},{\"hp\":100},{\"hp\":100},{\"hp\":100}]}";
    uint8_t cbuf[1024], dbuf[1024];
    size_t clen = 0, dlen = 0;
    ASSERT_EQ_INT(sh_ws_deflate_compress(u_ctx, (const uint8_t *)sample, strlen(sample), cbuf, sizeof(cbuf), &clen),
                  SH_DEFLATE_OK, "unit compress ok");
    ASSERT_TRUE(clen > 0u && clen < strlen(sample), "payload actually compressed");
    ASSERT_EQ_INT(sh_ws_deflate_decompress(u_ctx, cbuf, clen, dbuf, sizeof(dbuf), 65536u, &dlen),
                  SH_DEFLATE_OK, "unit decompress ok");
    ASSERT_EQ_INT(dlen, strlen(sample), "decompressed length matches");
    ASSERT_TRUE(memcmp(dbuf, sample, dlen) == 0, "decompressed bytes exact match");

    /* Decompression bomb > 65536 bytes -> SH_DEFLATE_TOO_LARGE */
    size_t bomb_src_len = 70000u;
    uint8_t *bomb_src = (uint8_t *)malloc(bomb_src_len);
    uint8_t *bomb_cmp = (uint8_t *)malloc(8192u);
    uint8_t *bomb_out = (uint8_t *)malloc(70000u);
    memset(bomb_src, 'A', bomb_src_len);
    size_t bomb_clen = 0u, bomb_dlen = 0u;
    ASSERT_EQ_INT(sh_ws_deflate_compress(u_ctx, bomb_src, bomb_src_len, bomb_cmp, 8192u, &bomb_clen),
                  SH_DEFLATE_OK, "compressed 70 KiB bomb into tiny payload");
    ASSERT_TRUE(bomb_clen < 512u, "70 KiB zeros/As compressed < 512 bytes");
    ASSERT_EQ_INT(sh_ws_deflate_decompress(u_ctx, bomb_cmp, bomb_clen, bomb_out, 70000u, 65536u, &bomb_dlen),
                  SH_DEFLATE_TOO_LARGE, "64 KiB cap rejects 70 KiB bomb with SH_DEFLATE_TOO_LARGE");

    /* 3. Live TCP WS E2E with permessage-deflate enabled */
    ShServerConfig cfg;
    sh_server_config_default(&cfg);
    cfg.port = 0;
    cfg.bind_loopback = true;
    cfg.ws_compression = true;
    cfg.max_conns = 128;

    ShServer *srv = sh_server_create(&cfg);
    ASSERT_TRUE(srv != NULL, "deflate server created");
    ASSERT_EQ_INT(sh_server_listen(srv), 0, "deflate server listening");
    uint16_t port = sh_server_port(srv);

    pthread_t th;
    ASSERT_EQ_INT(pthread_create(&th, NULL, server_thread_fn, srv), 0, "deflate server thread started");

    TestWsClient c;
    char hdr[1024];
    ASSERT_TRUE(ws_connect_ex(&c, port, "/ws", NULL, "sp.plain",
                              "permessage-deflate; client_max_window_bits", hdr, sizeof(hdr)),
                "deflate WS handshake 101");
    ASSERT_STR_CONTAINS(hdr, "Sec-WebSocket-Extensions: permessage-deflate; server_no_context_takeover; client_no_context_takeover",
                        "101 negotiated stateless permessage-deflate");
    ASSERT_TRUE(strstr(hdr, "client_max_window_bits") == NULL,
                "101 did NOT echo valueless client_max_window_bits");

    /* Compressed C2S hello (RSV1=1) -> uncompressed S2C welcome (RSV1=0) + presence.state (RSV1=0) */
    const char *hello_json = "{\"t\":\"hello\",\"rid\":1,\"playerId\":\"def1\",\"name\":\"DeflateUser\"}";
    ASSERT_EQ_INT(sh_ws_deflate_compress(u_ctx, (const uint8_t *)hello_json, strlen(hello_json), cbuf, sizeof(cbuf), &clen),
                  SH_DEFLATE_OK, "compress C2S hello");
    ASSERT_TRUE(ws_send_frame_ex(&c, SH_WS_OP_TEXT, true, cbuf, clen), "send compressed C2S hello (RSV1=1)");

    char msg[65536];
    uint8_t op = 0, rsv = 0;
    size_t rlen = 0;
    ASSERT_TRUE(ws_recv_frame_ex(&c, &op, &rsv, msg, sizeof(msg), &rlen) && op == SH_WS_OP_TEXT, "recv welcome");
    ASSERT_EQ_INT((rsv & SH_WS_RSV1_BIT), 0, "welcome MUST NOT be compressed (RSV1=0)");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"welcome\"", "welcome decoded from compressed C2S hello");

    ASSERT_TRUE(ws_recv_frame_ex(&c, &op, &rsv, msg, sizeof(msg), &rlen) && op == SH_WS_OP_TEXT, "recv id.token or presence.state");
    ASSERT_EQ_INT((rsv & SH_WS_RSV1_BIT), 0, "id.token/presence.state MUST NOT be compressed (RSV1=0)");
    if (strstr(msg, "\"t\":\"id.token\"") != NULL) {
        ASSERT_TRUE(ws_recv_frame_ex(&c, &op, &rsv, msg, sizeof(msg), &rlen) && op == SH_WS_OP_TEXT, "recv presence.state");
        ASSERT_EQ_INT((rsv & SH_WS_RSV1_BIT), 0, "presence.state MUST NOT be compressed (RSV1=0)");
    }
    ASSERT_STR_CONTAINS(msg, "\"t\":\"presence.state\"", "presence.state after welcome");
    ASSERT_TRUE(ws_recv_frame_ex(&c, &op, &rsv, msg, sizeof(msg), &rlen) && op == SH_WS_OP_TEXT, "recv queue.state");
    ASSERT_EQ_INT((rsv & SH_WS_RSV1_BIT), 0, "queue.state MUST NOT be compressed (RSV1=0)");

    /* Compressed C2S ping (RSV1=1) -> uncompressed S2C pong (RSV1=0) */
    const char *ping_json = "{\"t\":\"ping\",\"rid\":2,\"c\":777}";
    ASSERT_EQ_INT(sh_ws_deflate_compress(u_ctx, (const uint8_t *)ping_json, strlen(ping_json), cbuf, sizeof(cbuf), &clen),
                  SH_DEFLATE_OK, "compress C2S ping");
    ASSERT_TRUE(ws_send_frame_ex(&c, SH_WS_OP_TEXT, true, cbuf, clen), "send compressed C2S ping (RSV1=1)");
    ASSERT_TRUE(ws_recv_frame_ex(&c, &op, &rsv, msg, sizeof(msg), &rlen) && op == SH_WS_OP_TEXT, "recv pong");
    ASSERT_EQ_INT((rsv & SH_WS_RSV1_BIT), 0, "pong MUST NOT be compressed (RSV1=0)");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"pong\"", "pong decoded");
    ASSERT_STR_CONTAINS(msg, "\"c\":777", "pong echoed c");

    /* room.create + room.start -> verify room.state (RSV1=0), ok (RSV1=0), m.public (RSV1=1!), m.private (RSV1=1!) */
    ASSERT_TRUE(ws_send_text(&c, "{\"t\":\"room.create\",\"mode\":\"solo\",\"difficulty\":\"normal\",\"capacity\":1}"),
                "send room.create");
    ASSERT_TRUE(ws_recv_frame_ex(&c, &op, &rsv, msg, sizeof(msg), &rlen) && op == SH_WS_OP_TEXT, "recv room.state");
    ASSERT_EQ_INT((rsv & SH_WS_RSV1_BIT), 0, "room.state MUST NOT be compressed (RSV1=0)");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"room.state\"", "room.state received");

    ASSERT_TRUE(ws_send_text(&c, "{\"t\":\"room.start\",\"rid\":3,\"maxRounds\":1,\"bossRound\":0}"),
                "send room.start");

    bool saw_room_state = false, saw_ok = false, saw_comp_public = false, saw_comp_private = false;
    for (int i = 0; i < 16 && !(saw_room_state && saw_ok && saw_comp_public && saw_comp_private); i++) {
        if (!ws_recv_frame_ex(&c, &op, &rsv, msg, sizeof(msg), &rlen)) break;
        if (op == SH_WS_OP_PING) { (void)ws_send_frame(&c, SH_WS_OP_PONG, msg, rlen); continue; }
        if (op != SH_WS_OP_TEXT) continue;

        bool is_comp = (rsv & SH_WS_RSV1_BIT) != 0u;
        char decoded[65536];
        const char *text = msg;
        if (is_comp) {
            size_t out_n = 0u;
            ASSERT_EQ_INT(sh_ws_deflate_decompress(u_ctx, (const uint8_t *)msg, rlen,
                                                   (uint8_t *)decoded, sizeof(decoded) - 1u, 65536u, &out_n),
                          SH_DEFLATE_OK, "S2C compressed frame inflated cleanly");
            decoded[out_n] = '\0';
            text = decoded;
        }
        if (strstr(text, "\"t\":\"room.state\"") != NULL) {
            ASSERT_TRUE(!is_comp, "room.state sent with RSV1=0");
            saw_room_state = true;
        } else if (strstr(text, "\"t\":\"ok\"") != NULL && strstr(text, "\"rid\":3") != NULL) {
            ASSERT_TRUE(!is_comp, "ok sent with RSV1=0");
            saw_ok = true;
        } else if (strstr(text, "\"t\":\"m.public\"") != NULL) {
            ASSERT_TRUE(is_comp, "m.public sent compressed with RSV1=1");
            saw_comp_public = true;
        } else if (strstr(text, "\"t\":\"m.private\"") != NULL) {
            ASSERT_TRUE(is_comp, "m.private sent compressed with RSV1=1");
            saw_comp_private = true;
        }
    }
    ASSERT_TRUE(saw_room_state, "saw uncompressed room.state");
    ASSERT_TRUE(saw_ok, "saw uncompressed ok");
    ASSERT_TRUE(saw_comp_public, "saw compressed m.public (RSV1=1)");
    ASSERT_TRUE(saw_comp_private, "saw compressed m.private (RSV1=1)");
    ws_close(&c);

    /* 4. Live C2S decompression bomb -> server closes with 1009 */
    TestWsClient bc;
    ASSERT_TRUE(ws_connect_ex(&bc, port, "/ws", NULL, "sp.plain",
                              "permessage-deflate; client_max_window_bits", NULL, 0),
                "bomb test client connected");
    ASSERT_TRUE(ws_send_frame_ex(&bc, SH_WS_OP_TEXT, true, bomb_cmp, bomb_clen), "send 70 KiB compressed bomb");
    ASSERT_TRUE(ws_recv_frame_ex(&bc, &op, &rsv, msg, sizeof(msg), &rlen), "recv bomb close frame");
    ASSERT_EQ_INT(op, SH_WS_OP_CLOSE, "bomb closed socket");
    uint16_t close_code = (rlen >= 2u) ? (uint16_t)(((uint8_t)msg[0] << 8) | (uint8_t)msg[1]) : 0u;
    ASSERT_EQ_INT(close_code, 1009, "bomb rejected with WS close 1009");
    ws_close(&bc);

    /* 5. Live C2S corrupt deflate payload -> server closes with 1007 */
    TestWsClient cc;
    ASSERT_TRUE(ws_connect_ex(&cc, port, "/ws", NULL, "sp.plain",
                              "permessage-deflate; client_max_window_bits", NULL, 0),
                "corrupt deflate client connected");
    uint8_t bad_deflate[8] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xDE, 0xAD, 0xBE, 0xEF };
    ASSERT_TRUE(ws_send_frame_ex(&cc, SH_WS_OP_TEXT, true, bad_deflate, sizeof(bad_deflate)),
                "send corrupt deflate frame");
    ASSERT_TRUE(ws_recv_frame_ex(&cc, &op, &rsv, msg, sizeof(msg), &rlen), "recv corrupt close frame");
    ASSERT_EQ_INT(op, SH_WS_OP_CLOSE, "corrupt deflate closed socket");
    close_code = (rlen >= 2u) ? (uint16_t)(((uint8_t)msg[0] << 8) | (uint8_t)msg[1]) : 0u;
    ASSERT_EQ_INT(close_code, 1007, "corrupt deflate rejected with WS close 1007");
    ws_close(&cc);

    sh_server_stop(srv);
    pthread_join(th, NULL);
    sh_server_destroy(srv);

    /* 6. ws_compression = false disables extension negotiation */
    cfg.ws_compression = false;
    ShServer *srv_off = sh_server_create(&cfg);
    ASSERT_TRUE(srv_off != NULL, "ws-compression=off server created");
    ASSERT_EQ_INT(sh_server_listen(srv_off), 0, "ws-compression=off server listening");
    uint16_t port_off = sh_server_port(srv_off);

    pthread_t th_off;
    ASSERT_EQ_INT(pthread_create(&th_off, NULL, server_thread_fn, srv_off), 0, "ws-compression=off thread");
    TestWsClient oc;
    ASSERT_TRUE(ws_connect_ex(&oc, port_off, "/ws", NULL, "sp.plain",
                              "permessage-deflate; client_max_window_bits", hdr, sizeof(hdr)),
                "ws-compression=off handshake 101");
    ASSERT_TRUE(strstr(hdr, "Sec-WebSocket-Extensions") == NULL,
                "ws-compression=off omits Sec-WebSocket-Extensions");
    ws_close(&oc);

    sh_server_stop(srv_off);
    pthread_join(th_off, NULL);
    sh_server_destroy(srv_off);

    free(bomb_src);
    free(bomb_cmp);
    free(bomb_out);
    sh_ws_deflate_destroy(u_ctx);
}

/* =========================================================================
 * Test 9: Production Cluster Auth, Multi-Role Ops, OnlineLimit,
 *         Identity/Receipts & Disk Checkpoint Persistence E2E
 * ========================================================================= */

static int64_t test_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static bool ws_connect_with_extra_hdrs(
    TestWsClient *c, uint16_t port, const char *path,
    const char *extra_hdrs, char *out_hdr, size_t out_hdr_cap)
{
    memset(c, 0, sizeof(*c));
    c->fd = tcp_connect_loopback(port);
    c->mask_seq = 0x2468ACE1u;
    if (c->fd < 0) return false;

    char req[2048];
    int n = snprintf(req, sizeof(req),
                     "GET %s HTTP/1.1\r\n"
                     "Host: localhost\r\n"
                     "Upgrade: websocket\r\n"
                     "Connection: Upgrade\r\n"
                     "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                     "Sec-WebSocket-Version: 13\r\n"
                     "%s"
                     "\r\n",
                     path, extra_hdrs ? extra_hdrs : "");
    if (n <= 0 || (size_t)n >= sizeof(req) || !write_all(c->fd, req, (size_t)n)) {
        close(c->fd);
        c->fd = -1;
        return false;
    }

    size_t hdr_end = 0;
    while (c->rx_len < sizeof(c->rx)) {
        ssize_t r = read(c->fd, c->rx + c->rx_len, sizeof(c->rx) - c->rx_len);
        if (r <= 0) {
            if (r < 0 && errno == EINTR) continue;
            close(c->fd);
            c->fd = -1;
            return false;
        }
        c->rx_len += (size_t)r;
        for (size_t i = 0; i + 3 < c->rx_len; i++) {
            if (c->rx[i] == '\r' && c->rx[i + 1] == '\n' &&
                c->rx[i + 2] == '\r' && c->rx[i + 3] == '\n') {
                hdr_end = i + 4;
                break;
            }
        }
        if (hdr_end > 0) break;
    }
    if (hdr_end == 0) {
        close(c->fd);
        c->fd = -1;
        return false;
    }
    if (out_hdr && out_hdr_cap > 0) {
        size_t cp = hdr_end < (out_hdr_cap - 1) ? hdr_end : (out_hdr_cap - 1);
        memcpy(out_hdr, c->rx, cp);
        out_hdr[cp] = '\0';
    }
    bool is_101 = (hdr_end >= 12 && memcmp(c->rx, "HTTP/1.1 101", 12) == 0);
    size_t rem = c->rx_len - hdr_end;
    if (rem > 0) memmove(c->rx, c->rx + hdr_end, rem);
    c->rx_len = rem;
    if (!is_101) {
        close(c->fd);
        c->fd = -1;
        return false;
    }
    return true;
}

static void remove_dir_recursive_shallow(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    char path[1024];
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        snprintf(path, sizeof(path), "%s/%s", dir, de->d_name);
        struct stat st;
        if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
            remove_dir_recursive_shallow(path);
        } else {
            unlink(path);
        }
    }
    closedir(d);
    rmdir(dir);
}

/* 9.1 Multi-Role /healthz Policy */
static void test_prod_multirole_healthz(void) {
    char resp[4096];

    /* ingress -> 404 on /healthz */
    ShServerConfig cfg;
    sh_server_config_default(&cfg);
    cfg.port = 0;
    cfg.bind_loopback = true;
    cfg.role = SH_ROLE_INGRESS;
    cfg.node_id = "ing-1";
    cfg.max_conns = 64;
    ShServer *srv = sh_server_create(&cfg);
    ASSERT_TRUE(srv != NULL && sh_server_listen(srv) == 0, "ingress server started");
    pthread_t th;
    ASSERT_EQ_INT(pthread_create(&th, NULL, server_thread_fn, srv), 0, "ingress thread");
    ASSERT_TRUE(http_get(sh_server_port(srv), "/healthz", resp, sizeof(resp)), "ingress GET /healthz");
    ASSERT_STR_CONTAINS(resp, "404 Not Found", "ingress /healthz returns 404");
    sh_server_stop(srv);
    pthread_join(th, NULL);
    sh_server_destroy(srv);

    /* game-node -> 404 on /healthz */
    sh_server_config_default(&cfg);
    cfg.port = 0;
    cfg.bind_loopback = true;
    cfg.role = SH_ROLE_GAME_NODE;
    cfg.node_id = "gn-1";
    cfg.max_conns = 64;
    srv = sh_server_create(&cfg);
    ASSERT_TRUE(srv != NULL && sh_server_listen(srv) == 0, "game-node server started");
    ASSERT_EQ_INT(pthread_create(&th, NULL, server_thread_fn, srv), 0, "game-node thread");
    ASSERT_TRUE(http_get(sh_server_port(srv), "/healthz", resp, sizeof(resp)), "game-node GET /healthz");
    ASSERT_STR_CONTAINS(resp, "404 Not Found", "game-node /healthz returns 404");
    sh_server_stop(srv);
    pthread_join(th, NULL);
    sh_server_destroy(srv);

    /* allow_healthz_on_all_roles = true overrides game-node 404 */
    cfg.allow_healthz_on_all_roles = true;
    srv = sh_server_create(&cfg);
    ASSERT_TRUE(srv != NULL && sh_server_listen(srv) == 0, "game-node allow_healthz server started");
    ASSERT_EQ_INT(pthread_create(&th, NULL, server_thread_fn, srv), 0, "game-node allow_healthz thread");
    ASSERT_TRUE(http_get(sh_server_port(srv), "/healthz", resp, sizeof(resp)), "game-node override GET /healthz");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "allow_healthz_on_all_roles returns 200");
    ASSERT_STR_CONTAINS(resp, "\"role\":\"game-node\"", "override /healthz shows game-node role");
    sh_server_stop(srv);
    pthread_join(th, NULL);
    sh_server_destroy(srv);

    /* coordinator -> 200 OK with full production JSON fields */
    sh_server_config_default(&cfg);
    cfg.port = 0;
    cfg.bind_loopback = true;
    cfg.role = SH_ROLE_COORDINATOR;
    cfg.node_id = "coord-1";
    cfg.max_conns = 64;
    srv = sh_server_create(&cfg);
    ASSERT_TRUE(srv != NULL && sh_server_listen(srv) == 0, "coordinator server started");
    ASSERT_EQ_INT(pthread_create(&th, NULL, server_thread_fn, srv), 0, "coordinator thread");
    ASSERT_TRUE(http_get(sh_server_port(srv), "/healthz", resp, sizeof(resp)), "coordinator GET /healthz");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "coordinator /healthz returns 200");
    ASSERT_STR_CONTAINS(resp, "\"role\":\"coordinator\"", "coordinator /healthz role field");
    ASSERT_STR_CONTAINS(resp, "\"nodeId\":\"coord-1\"", "coordinator /healthz nodeId field");
    ASSERT_STR_CONTAINS(resp, "\"maintenance\":false", "coordinator /healthz maintenance field");
    ASSERT_STR_CONTAINS(resp, "\"maxOnline\":0", "coordinator /healthz maxOnline field");
    ASSERT_STR_CONTAINS(resp, "\"dataLoaded\":false", "coordinator /healthz dataLoaded field");
    ASSERT_STR_CONTAINS(resp, "\"persistBackend\":\"none\"", "coordinator /healthz persistBackend field");
    sh_server_stop(srv);
    pthread_join(th, NULL);
    sh_server_destroy(srv);
}

/* 9.2 Signed RPC + Replay Defense */
static void test_prod_signed_rpc_and_replay(void) {
    static const char SECRET[] = "0123456789abcdef0123456789abcdef_cluster_secret";
    static const char NODE_ID[] = "coord-rpc-1";

    /* First verify 403 when cluster_secret is unset */
    ShServerConfig ncfg;
    sh_server_config_default(&ncfg);
    ncfg.port = 0;
    ncfg.bind_loopback = true;
    ncfg.role = SH_ROLE_COORDINATOR;
    ncfg.max_conns = 64;
    ShServer *nsrv = sh_server_create(&ncfg);
    ASSERT_TRUE(nsrv != NULL && sh_server_listen(nsrv) == 0, "no-secret coordinator started");
    pthread_t nth;
    ASSERT_EQ_INT(pthread_create(&nth, NULL, server_thread_fn, nsrv), 0, "no-secret thread");
    char resp[8192];
    ASSERT_TRUE(http_raw_req(sh_server_port(nsrv),
        "POST /_cluster/rpc HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Content-Length: 19\r\n"
        "Connection: close\r\n\r\n"
        "{\"method\":\"health\"}", resp, sizeof(resp)), "no-secret rpc request");
    ASSERT_STR_CONTAINS(resp, "403 Forbidden", "POST /_cluster/rpc returns 403 without secret");
    sh_server_stop(nsrv);
    pthread_join(nth, NULL);
    sh_server_destroy(nsrv);

    /* Now start coordinator with cluster_secret */
    ShServerConfig cfg;
    sh_server_config_default(&cfg);
    cfg.port = 0;
    cfg.bind_loopback = true;
    cfg.role = SH_ROLE_COORDINATOR;
    cfg.node_id = NODE_ID;
    cfg.cluster_secret = SECRET;
    cfg.max_conns = 64;

    ShServer *srv = sh_server_create(&cfg);
    ASSERT_TRUE(srv != NULL && sh_server_listen(srv) == 0, "rpc coordinator started");
    uint16_t port = sh_server_port(srv);
    pthread_t th;
    ASSERT_EQ_INT(pthread_create(&th, NULL, server_thread_fn, srv), 0, "rpc coordinator thread");

    ShRpcAuth cli_rpc;
    ASSERT_TRUE(sh_rpc_auth_init(&cli_rpc, (const uint8_t *)SECRET, strlen(SECRET),
                                 NODE_ID, SH_RPC_DEFAULT_MAX_AGE_MS,
                                 SH_RPC_DEFAULT_MAX_FUTURE_MS, 128),
                "client ShRpcAuth init");

    /* Missing headers -> 401 */
    const char *health_body = "{\"method\":\"health\"}";
    char req[4096];
    snprintf(req, sizeof(req),
             "POST /_cluster/rpc HTTP/1.1\r\n"
             "Host: localhost\r\n"
             "Content-Length: %zu\r\n"
             "Connection: close\r\n\r\n%s",
             strlen(health_body), health_body);
    ASSERT_TRUE(http_raw_req(port, req, resp, sizeof(resp)), "rpc missing headers");
    ASSERT_STR_CONTAINS(resp, "401 Unauthorized", "rpc missing headers returns 401");

    /* Valid signed health RPC -> 200 OK */
    ShRpcHeaders hdrs;
    ASSERT_TRUE(sh_rpc_sign(&cli_rpc, SH_RPC_PATH,
                            (const uint8_t *)health_body, strlen(health_body),
                            test_now_ms(), NULL, &hdrs),
                "sign health rpc");
    snprintf(req, sizeof(req),
             "POST /_cluster/rpc HTTP/1.1\r\n"
             "Host: localhost\r\n"
             "X-Ark-Cluster-Rpc-Ts: %s\r\n"
             "X-Ark-Cluster-Rpc-Nonce: %s\r\n"
             "X-Ark-Cluster-Rpc-Sig: %s\r\n"
             "Content-Length: %zu\r\n"
             "Connection: close\r\n\r\n%s",
             hdrs.time_str, hdrs.nonce, hdrs.signature,
             strlen(health_body), health_body);
    ASSERT_TRUE(http_raw_req(port, req, resp, sizeof(resp)), "signed rpc health");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "signed rpc health 200 OK");
    ASSERT_STR_CONTAINS(resp, "\"ok\":true", "signed rpc health ok:true");
    ASSERT_STR_CONTAINS(resp, "\"role\":\"coordinator\"", "signed rpc health role");
    ASSERT_STR_CONTAINS(resp, "\"nodeId\":\"coord-rpc-1\"", "signed rpc health nodeId");

    /* Replay exact same request (same nonce) -> 401 Unauthorized */
    ASSERT_TRUE(http_raw_req(port, req, resp, sizeof(resp)), "replayed rpc health");
    ASSERT_STR_CONTAINS(resp, "401 Unauthorized", "replayed rpc nonce rejected with 401");

    /* Tampered signature -> 401 Unauthorized */
    ShRpcHeaders bad_hdrs;
    ASSERT_TRUE(sh_rpc_sign(&cli_rpc, SH_RPC_PATH,
                            (const uint8_t *)health_body, strlen(health_body),
                            test_now_ms(), NULL, &bad_hdrs),
                "sign for tamper test");
    bad_hdrs.signature[0] = (bad_hdrs.signature[0] == 'a') ? 'b' : 'a';
    snprintf(req, sizeof(req),
             "POST /_cluster/rpc HTTP/1.1\r\n"
             "Host: localhost\r\n"
             "X-Ark-Cluster-Rpc-Ts: %s\r\n"
             "X-Ark-Cluster-Rpc-Nonce: %s\r\n"
             "X-Ark-Cluster-Rpc-Sig: %s\r\n"
             "Content-Length: %zu\r\n"
             "Connection: close\r\n\r\n%s",
             bad_hdrs.time_str, bad_hdrs.nonce, bad_hdrs.signature,
             strlen(health_body), health_body);
    ASSERT_TRUE(http_raw_req(port, req, resp, sizeof(resp)), "tampered rpc sig");
    ASSERT_STR_CONTAINS(resp, "401 Unauthorized", "tampered rpc signature rejected with 401");

    /* ticket.issue RPC -> returns verifiable admission ticket */
    const char *ti_body =
        "{\"method\":\"ticket.issue\",\"sessionId\":\"sess-9\",\"roomCode\":\"WXYZ\","
        "\"assignmentId\":\"asgn-77\",\"nodeId\":\"gn-9\",\"role\":\"player\",\"build\":\"stronghold-c1\",\"protocol\":1}";
    ASSERT_TRUE(sh_rpc_sign(&cli_rpc, SH_RPC_PATH,
                            (const uint8_t *)ti_body, strlen(ti_body),
                            test_now_ms(), NULL, &hdrs),
                "sign ticket.issue rpc");
    snprintf(req, sizeof(req),
             "POST /_cluster/rpc HTTP/1.1\r\n"
             "Host: localhost\r\n"
             "X-Ark-Cluster-Rpc-Ts: %s\r\n"
             "X-Ark-Cluster-Rpc-Nonce: %s\r\n"
             "X-Ark-Cluster-Rpc-Sig: %s\r\n"
             "Content-Length: %zu\r\n"
             "Connection: close\r\n\r\n%s",
             hdrs.time_str, hdrs.nonce, hdrs.signature,
             strlen(ti_body), ti_body);
    ASSERT_TRUE(http_raw_req(port, req, resp, sizeof(resp)), "signed rpc ticket.issue");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "ticket.issue 200 OK");
    char issued_ticket[SH_TICKET_MAX_BYTES + 1u];
    ASSERT_TRUE(extract_json_str_field(resp, "ticket", issued_ticket, sizeof(issued_ticket)),
                "extracted signed ticket from ticket.issue");

    ShTicketAuthority ta;
    ASSERT_TRUE(sh_ticket_authority_init(&ta, (const uint8_t *)SECRET, strlen(SECRET), NULL,
                                         SH_TICKET_DEFAULT_TTL_MS, SH_TICKET_MAX_FUTURE_SKEW_MS),
                "ticket authority init for verify");
    ShTicketClaims exp_claims;
    memset(&exp_claims, 0, sizeof(exp_claims));
    strcpy(exp_claims.session_id, "sess-9");
    strcpy(exp_claims.room_code, "WXYZ");
    strcpy(exp_claims.assignment_id, "asgn-77");
    strcpy(exp_claims.node_id, "gn-9");
    strcpy(exp_claims.role, "player");
    strcpy(exp_claims.build, "stronghold-c1");
    exp_claims.protocol = 1;
    ASSERT_TRUE(sh_ticket_verify(&ta, issued_ticket, strlen(issued_ticket), &exp_claims, test_now_ms(), NULL),
                "ticket from ticket.issue verifies with sh_ticket_verify");

    /* Unknown method -> 400 Bad Request */
    const char *unk_body = "{\"method\":\"does.not.exist\"}";
    ASSERT_TRUE(sh_rpc_sign(&cli_rpc, SH_RPC_PATH,
                            (const uint8_t *)unk_body, strlen(unk_body),
                            test_now_ms(), NULL, &hdrs),
                "sign unknown rpc");
    snprintf(req, sizeof(req),
             "POST /_cluster/rpc HTTP/1.1\r\n"
             "Host: localhost\r\n"
             "X-Ark-Cluster-Rpc-Ts: %s\r\n"
             "X-Ark-Cluster-Rpc-Nonce: %s\r\n"
             "X-Ark-Cluster-Rpc-Sig: %s\r\n"
             "Content-Length: %zu\r\n"
             "Connection: close\r\n\r\n%s",
             hdrs.time_str, hdrs.nonce, hdrs.signature,
             strlen(unk_body), unk_body);
    ASSERT_TRUE(http_raw_req(port, req, resp, sizeof(resp)), "unknown rpc method");
    ASSERT_STR_CONTAINS(resp, "400 Bad Request", "unknown rpc method returns 400");
    ASSERT_STR_CONTAINS(resp, "unknown_method", "unknown rpc error code");

    sh_rpc_auth_destroy(&cli_rpc);
    sh_server_stop(srv);
    pthread_join(th, NULL);
    sh_server_destroy(srv);
}

/* 9.3 Full game-node Prepare + WS /_cluster/game Bind & Play */
static void test_prod_gamenode_prepare_and_bind(void) {
    static const char SECRET[] = "fedcba9876543210fedcba9876543210_gamenode_key";
    static const char NODE_ID[] = "gn-play-1";

    ShServerConfig cfg;
    sh_server_config_default(&cfg);
    cfg.port = 0;
    cfg.bind_loopback = true;
    cfg.role = SH_ROLE_GAME_NODE;
    cfg.node_id = NODE_ID;
    cfg.cluster_secret = SECRET;
    cfg.match_tick_ms = 15;
    cfg.max_conns = 64;

    ShServer *srv = sh_server_create(&cfg);
    ASSERT_TRUE(srv != NULL && sh_server_listen(srv) == 0, "game-node prepare server started");
    uint16_t port = sh_server_port(srv);
    pthread_t th;
    ASSERT_EQ_INT(pthread_create(&th, NULL, server_thread_fn, srv), 0, "game-node thread");

    ShRpcAuth cli_rpc;
    ASSERT_TRUE(sh_rpc_auth_init(&cli_rpc, (const uint8_t *)SECRET, strlen(SECRET),
                                 NODE_ID, SH_RPC_DEFAULT_MAX_AGE_MS,
                                 SH_RPC_DEFAULT_MAX_FUTURE_MS, 64),
                "client rpc init for prepare");

    /* Send signed POST /_cluster/rpc/prepare with split TCP write (headers then body) */
    const char *prep_body = "{\"matchId\":707,\"sessionId\":\"hero-gn\",\"mode\":\"solo\",\"maxRounds\":1,\"bossRound\":0}";
    ShRpcHeaders hdrs;
    ASSERT_TRUE(sh_rpc_sign(&cli_rpc, SH_RPC_PREPARE_PATH,
                            (const uint8_t *)prep_body, strlen(prep_body),
                            test_now_ms(), NULL, &hdrs),
                "sign prepare rpc");

    char hdr_part[1024];
    int hlen = snprintf(hdr_part, sizeof(hdr_part),
                        "POST /_cluster/rpc/prepare HTTP/1.1\r\n"
                        "Host: localhost\r\n"
                        "X-Ark-Cluster-Rpc-Ts: %s\r\n"
                        "X-Ark-Cluster-Rpc-Nonce: %s\r\n"
                        "X-Ark-Cluster-Rpc-Sig: %s\r\n"
                        "Content-Length: %zu\r\n"
                        "Connection: close\r\n\r\n",
                        hdrs.time_str, hdrs.nonce, hdrs.signature, strlen(prep_body));
    int pfd = tcp_connect_loopback(port);
    ASSERT_TRUE(pfd >= 0, "prepare tcp connected");
    ASSERT_TRUE(write_all(pfd, hdr_part, (size_t)hlen), "write prepare headers");
    struct timespec pause_ts = { 0, 5000000L }; /* 5 ms split */
    nanosleep(&pause_ts, NULL);
    ASSERT_TRUE(write_all(pfd, prep_body, strlen(prep_body)), "write prepare body");
    char resp[8192];
    ASSERT_TRUE(read_http_full(pfd, resp, sizeof(resp)) > 0, "read prepare response");
    close(pfd);

    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "POST /_cluster/rpc/prepare 200 OK");
    ASSERT_STR_CONTAINS(resp, "\"matchId\":707", "prepare returned matchId 707");
    char ticket[SH_TICKET_MAX_BYTES + 1u];
    ASSERT_TRUE(extract_json_str_field(resp, "ticket", ticket, sizeof(ticket)) && strlen(ticket) > 40u,
                "prepare returned signed admission ticket");

    /* Connect WS to /_cluster/game */
    TestWsClient gc;
    ASSERT_TRUE(ws_connect(&gc, port, "/_cluster/game", NULL, "sp.plain", NULL, 0),
                "WS connected to /_cluster/game");

    /* Bad ticket must be rejected with BAD_TICKET */
    char msg[65536];
    ASSERT_TRUE(ws_send_text(&gc, "{\"t\":\"cluster.bind\",\"ticket\":\"bad.ticket\",\"rid\":1}"),
                "send bad cluster.bind");
    ASSERT_TRUE(ws_recv_matching(&gc, "\"t\":\"error\"", "\"code\":\"BAD_TICKET\"", msg, sizeof(msg), 8),
                "bad ticket rejected with BAD_TICKET");

    /* Valid ticket binds seat 0 -> cluster.bound + cluster.started + m.public + m.private */
    char bind_cmd[SH_TICKET_MAX_BYTES + 128u];
    snprintf(bind_cmd, sizeof(bind_cmd), "{\"t\":\"cluster.bind\",\"ticket\":\"%s\",\"rid\":2}", ticket);
    ASSERT_TRUE(ws_send_text(&gc, bind_cmd), "send valid cluster.bind");
    ASSERT_TRUE(ws_recv_matching(&gc, "\"t\":\"cluster.bound\"", "\"matchId\":707", msg, sizeof(msg), 16),
                "recv cluster.bound");
    ASSERT_STR_CONTAINS(msg, "\"seat\":0", "cluster.bound seat 0");
    ASSERT_STR_CONTAINS(msg, "\"rid\":2", "cluster.bound rid 2");
    ASSERT_TRUE(ws_recv_matching(&gc, "\"t\":\"cluster.started\"", "\"matchId\":707", msg, sizeof(msg), 16),
                "recv cluster.started");
    ASSERT_TRUE(ws_recv_matching(&gc, "\"t\":\"m.public\"", "\"phase\":\"INFO_CHECK\"", msg, sizeof(msg), 16),
                "recv initial m.public on game-node");
    ASSERT_TRUE(ws_recv_matching(&gc, "\"t\":\"m.private\"", "\"seat\":0", msg, sizeof(msg), 16),
                "recv initial m.private on game-node");

    /* Play live match directly on bound game-node socket */
    ASSERT_TRUE(ws_send_text(&gc, "{\"t\":\"g.pickBand\",\"band\":0,\"rid\":3}"), "send g.pickBand on game-node");
    ASSERT_TRUE(ws_recv_matching(&gc, "\"t\":\"ok\"", "\"rid\":3", msg, sizeof(msg), 16),
                "game-node accepted g.pickBand");

    /* Second bind with same ticket rejected */
    TestWsClient gc2;
    ASSERT_TRUE(ws_connect(&gc2, port, "/_cluster/game", NULL, "sp.plain", NULL, 0),
                "second WS connected to /_cluster/game");
    ASSERT_TRUE(ws_send_text(&gc2, bind_cmd), "send duplicate cluster.bind");
    ASSERT_TRUE(ws_recv_matching(&gc2, "\"t\":\"error\"", "\"code\":\"BAD_TICKET\"", msg, sizeof(msg), 8),
                "duplicate bind rejected with BAD_TICKET");

    ws_close(&gc2);
    ws_close(&gc);
    sh_rpc_auth_destroy(&cli_rpc);
    sh_server_stop(srv);
    pthread_join(th, NULL);
    sh_server_destroy(srv);
}

/* 9.4 Coordinator Binary Mux WS /_cluster/link */
static void test_prod_coordinator_cluster_link(void) {
    static const char SECRET[] = "abcdef0123456789abcdef0123456789_link_secret";
    static const char NODE_ID[] = "coord-link-1";

    ShServerConfig cfg;
    sh_server_config_default(&cfg);
    cfg.port = 0;
    cfg.bind_loopback = true;
    cfg.role = SH_ROLE_COORDINATOR;
    cfg.node_id = NODE_ID;
    cfg.cluster_secret = SECRET;
    cfg.max_conns = 64;

    ShServer *srv = sh_server_create(&cfg);
    ASSERT_TRUE(srv != NULL && sh_server_listen(srv) == 0, "coordinator link server started");
    uint16_t port = sh_server_port(srv);
    pthread_t th;
    ASSERT_EQ_INT(pthread_create(&th, NULL, server_thread_fn, srv), 0, "coordinator link thread");

    ShLinkAuth cli_link;
    ASSERT_TRUE(sh_link_auth_init(&cli_link, (const uint8_t *)SECRET, strlen(SECRET),
                                  NODE_ID, SH_RPC_DEFAULT_MAX_AGE_MS,
                                  SH_RPC_DEFAULT_MAX_FUTURE_MS, 64),
                "client ShLinkAuth init");

    TestWsClient lc;
    char hdr[1024];

    /* 1. Missing auth headers -> 401 */
    ASSERT_TRUE(!ws_connect_with_extra_hdrs(&lc, port, "/_cluster/link", NULL, hdr, sizeof(hdr)),
                "/_cluster/link rejects missing auth");
    ASSERT_STR_CONTAINS(hdr, "401 Unauthorized", "/_cluster/link missing auth -> 401");

    /* 2. Bad X-Ark-Cluster-Link-Proof -> 401 */
    ASSERT_TRUE(!ws_connect_with_extra_hdrs(&lc, port, "/_cluster/link",
        "X-Ark-Cluster-Link-Nonce: 00112233445566778899aabbccddeeff\r\n"
        "X-Ark-Cluster-Link-Proof: ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff\r\n",
        hdr, sizeof(hdr)),
        "/_cluster/link rejects bad proof");
    ASSERT_STR_CONTAINS(hdr, "401 Unauthorized", "/_cluster/link bad proof -> 401");

    /* 3. Valid sh_link_sign mutual auth -> 101 + valid X-Ark-Cluster-Link-Proof */
    ShRpcHeaders lhdr;
    ASSERT_TRUE(sh_link_sign(&cli_link, test_now_ms(), NULL, &lhdr), "sh_link_sign succeeded");
    char auth_hdrs[512];
    snprintf(auth_hdrs, sizeof(auth_hdrs),
             "X-Ark-Cluster-Link-Scope: %s\r\n"
             "X-Ark-Cluster-Link-Ts: %s\r\n"
             "X-Ark-Cluster-Link-Nonce: %s\r\n"
             "X-Ark-Cluster-Link-Sig: %s\r\n",
             lhdr.scope, lhdr.time_str, lhdr.nonce, lhdr.signature);
    ASSERT_TRUE(ws_connect_with_extra_hdrs(&lc, port, "/_cluster/link", auth_hdrs, hdr, sizeof(hdr)),
                "/_cluster/link upgraded 101 with valid sh_link_sign");
    const char *p_hdr = strstr(hdr, "X-Ark-Cluster-Link-Proof: ");
    ASSERT_TRUE(p_hdr != NULL, "101 includes X-Ark-Cluster-Link-Proof");
    if (p_hdr) {
        char srv_proof[65];
        memcpy(srv_proof, p_hdr + 26, 64);
        srv_proof[64] = '\0';
        ASSERT_TRUE(sh_link_verify_proof(&cli_link, lhdr.nonce, srv_proof),
                    "coordinator 101 X-Ark-Cluster-Link-Proof verified");
    }

    /* 4. Replay of same link upgrade nonce -> 401 */
    TestWsClient lc_rep;
    ASSERT_TRUE(!ws_connect_with_extra_hdrs(&lc_rep, port, "/_cluster/link", auth_hdrs, hdr, sizeof(hdr)),
                "/_cluster/link rejects replayed nonce");
    ASSERT_STR_CONTAINS(hdr, "401 Unauthorized", "/_cluster/link replay -> 401");

    /* 5. Binary mux frames: SH_LINK_OP_OPEN + SH_LINK_OP_DATA(ping) -> binary SH_LINK_OP_DATA(pong) */
    uint8_t bin_tx[512];
    size_t open_len = sh_link_encode_open(bin_tx, sizeof(bin_tx), 42u, "127.0.0.1", "http://localhost", "http", NULL);
    ASSERT_TRUE(open_len > 0u, "encoded SH_LINK_OP_OPEN");
    ASSERT_TRUE(ws_send_frame(&lc, SH_WS_OP_BIN, bin_tx, open_len), "sent binary SH_LINK_OP_OPEN");

    const char *ping_js = "{\"t\":\"ping\",\"rid\":77}";
    size_t data_len = sh_link_encode_data(bin_tx, sizeof(bin_tx), 42u,
                                          (const uint8_t *)ping_js, strlen(ping_js));
    ASSERT_TRUE(data_len > 0u, "encoded SH_LINK_OP_DATA(ping)");
    ASSERT_TRUE(ws_send_frame(&lc, SH_WS_OP_BIN, bin_tx, data_len), "sent binary SH_LINK_OP_DATA(ping)");

    uint8_t rop = 0;
    char rx_bin[1024];
    size_t rx_len = 0;
    ASSERT_TRUE(ws_recv_frame(&lc, &rop, rx_bin, sizeof(rx_bin), &rx_len), "recv binary mux response");
    ASSERT_EQ_INT(rop, SH_WS_OP_BIN, "mux response is binary WS frame");
    ShLinkDecoded dec;
    ShLinkFanoutTarget targs[4];
    ASSERT_EQ_INT(sh_link_decode((const uint8_t *)rx_bin, rx_len, SH_LINK_FROM_COORDINATOR, &dec, targs, 4),
                  SH_LINK_OK, "decoded coordinator binary mux frame");
    ASSERT_EQ_INT(dec.op, SH_LINK_OP_DATA, "mux response op is SH_LINK_OP_DATA");
    ASSERT_EQ_INT(dec.conn_id, 42, "mux response conn_id matches 42");
    char pong_txt[512];
    size_t cp = dec.data_len < (sizeof(pong_txt) - 1) ? dec.data_len : (sizeof(pong_txt) - 1);
    memcpy(pong_txt, dec.data_ptr, cp);
    pong_txt[cp] = '\0';
    ASSERT_STR_CONTAINS(pong_txt, "\"t\":\"pong\"", "mux binary frame contains pong");
    ASSERT_STR_CONTAINS(pong_txt, "\"rid\":77", "mux binary frame echoed rid 77");
    ASSERT_STR_CONTAINS(pong_txt, "\"loadState\":\"normal\"", "mux binary frame includes loadState");

    /* 6. Direct proof-header handshake also works */
    char direct_nonce[] = "00112233445566778899aabbccddeeff";
    char direct_proof[65];
    ASSERT_TRUE(sh_link_proof(&cli_link, direct_nonce, direct_proof), "computed direct sh_link_proof");
    snprintf(auth_hdrs, sizeof(auth_hdrs),
             "X-Ark-Cluster-Link-Nonce: %s\r\n"
             "X-Ark-Cluster-Link-Proof: %s\r\n",
             direct_nonce, direct_proof);
    TestWsClient lc2;
    ASSERT_TRUE(ws_connect_with_extra_hdrs(&lc2, port, "/_cluster/link", auth_hdrs, hdr, sizeof(hdr)),
                "/_cluster/link upgraded 101 with valid X-Ark-Cluster-Link-Proof");

    ws_close(&lc2);
    ws_close(&lc);
    sh_link_auth_destroy(&cli_link);
    sh_server_stop(srv);
    pthread_join(th, NULL);
    sh_server_destroy(srv);
}

/* 9.5 onlineLimit Hot-Reload */
static void test_prod_online_limit_hot_reload(void) {
    char lim_path[256];
    snprintf(lim_path, sizeof(lim_path), "/tmp/sh_srv_limit_%ld.json", (long)getpid());
    write_test_file(lim_path, "{\"limit\":1,\"maintenance\":1}");

    ShServerConfig cfg;
    sh_server_config_default(&cfg);
    cfg.port = 0;
    cfg.bind_loopback = true;
    cfg.limit_file = lim_path;
    cfg.max_conns = 64;

    ShServer *srv = sh_server_create(&cfg);
    ASSERT_TRUE(srv != NULL && sh_server_listen(srv) == 0, "onlineLimit server started");
    uint16_t port = sh_server_port(srv);
    pthread_t th;
    ASSERT_EQ_INT(pthread_create(&th, NULL, server_thread_fn, srv), 0, "onlineLimit thread");

    /* Maintenance=1 -> WS hello succeeds, room.create rejected with MAINTENANCE */
    TestWsClient c1;
    char msg[16384];
    ASSERT_TRUE(ws_connect(&c1, port, "/ws", NULL, "sp.plain", NULL, 0), "c1 connected in maintenance");
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"hello\",\"playerId\":\"m1\",\"rid\":1}"), "c1 hello in maintenance");
    ASSERT_TRUE(ws_recv_text_expect(&c1, "presence.state", msg, sizeof(msg)), "c1 recv welcome");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"welcome\"", "c1 hello succeeds in maintenance");
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.create\",\"mode\":\"solo\",\"difficulty\":\"NORMAL\",\"rid\":2}"), "c1 room.create in maintenance");
    ASSERT_TRUE(ws_recv_text_expect(&c1, "presence.state", msg, sizeof(msg)), "c1 recv maintenance err");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"error\"", "maintenance=1 returns t:error");
    ASSERT_STR_CONTAINS(msg, "\"code\":\"MAINTENANCE\"", "maintenance=1 rejects room.create with MAINTENANCE");

    /* Flip maintenance=0, limit=1 via atomic rename + trigger poll */
    char lim_tmp[280];
    snprintf(lim_tmp, sizeof(lim_tmp), "%s.tmp", lim_path);
    write_test_file(lim_tmp, "{\"limit\":1,\"maintenance\":0}");
    ASSERT_EQ_INT(rename(lim_tmp, lim_path), 0, "atomic update limit file to maintenance=0");
    sh_server_poll_online_limit(srv);

    /* Now c1 room.create succeeds */
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.create\",\"mode\":\"solo\",\"difficulty\":\"NORMAL\",\"rid\":3}"), "c1 room.create after maintenance off");
    ASSERT_TRUE(ws_recv_text_expect(&c1, "presence.state", msg, sizeof(msg)), "c1 recv room.state");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"room.state\"", "c1 room.create succeeded after maintenance=0");

    /* Second client exceeds limit=1 -> SERVER_FULL */
    TestWsClient c2;
    ASSERT_TRUE(ws_connect(&c2, port, "/ws", NULL, "sp.plain", NULL, 0), "c2 connected at limit");
    ASSERT_TRUE(ws_send_text(&c2, "{\"t\":\"hello\",\"playerId\":\"m2\",\"rid\":3}"), "c2 hello at limit");
    ASSERT_TRUE(ws_recv_text_expect(&c2, "presence.state", msg, sizeof(msg)), "c2 recv server full err");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"error\"", "limit=1 returns t:error");
    ASSERT_STR_CONTAINS(msg, "\"code\":\"SERVER_FULL\"", "limit=1 rejects 2nd hello with SERVER_FULL");

    /* Raise limit=10 -> c2 hello succeeds and pong shows loadState normal */
    write_test_file(lim_tmp, "{\"limit\":10,\"maintenance\":0}");
    ASSERT_EQ_INT(rename(lim_tmp, lim_path), 0, "atomic update limit file to limit=10");
    sh_server_poll_online_limit(srv);

    ASSERT_TRUE(ws_send_text(&c2, "{\"t\":\"hello\",\"playerId\":\"m2\",\"rid\":4}"), "c2 hello after limit raised");
    ASSERT_TRUE(ws_recv_text_expect(&c2, "presence.state", msg, sizeof(msg)), "c2 recv welcome");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"welcome\"", "c2 hello succeeded after limit raised");

    ASSERT_TRUE(ws_send_text(&c2, "{\"t\":\"ping\",\"rid\":5}"), "c2 send ping");
    ASSERT_TRUE(ws_recv_text_expect(&c2, "presence.state", msg, sizeof(msg)), "c2 recv pong");
    ASSERT_STR_CONTAINS(msg, "\"loadState\":\"normal\"", "pong includes loadState normal");

    ws_close(&c2);
    ws_close(&c1);
    sh_server_stop(srv);
    pthread_join(th, NULL);
    sh_server_destroy(srv);
    unlink(lim_path);
}

/* 9.6 Real POST /api/identity & m.receipt / rc.verify */
static void test_prod_identity_and_receipts(void) {
    static const char ID_SECRET[] = "11112222333344445555666677778888_identity_key";
    static const char RC_SECRET[] = "9999aaaabbbbccccddddeeeeffff0000_receipt_key";

    ShServerConfig cfg;
    sh_server_config_default(&cfg);
    cfg.port = 0;
    cfg.bind_loopback = true;
    cfg.identity_secret = ID_SECRET;
    cfg.result_secret = RC_SECRET;
    cfg.match_tick_ms = 10;
    cfg.max_conns = 64;

    ShServer *srv = sh_server_create(&cfg);
    ASSERT_TRUE(srv != NULL && sh_server_listen(srv) == 0, "identity/receipt server started");
    uint16_t port = sh_server_port(srv);
    pthread_t th;
    ASSERT_EQ_INT(pthread_create(&th, NULL, server_thread_fn, srv), 0, "identity/receipt thread");

    /* 1. POST /api/identity -> Set-Cookie: sp_id=id1.* verifiable by sh_identity_verify */
    char resp[4096];
    ASSERT_TRUE(http_raw_req(port,
        "POST /api/identity HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Origin: http://localhost\r\n"
        "Content-Length: 2\r\n"
        "Connection: close\r\n\r\n{}", resp, sizeof(resp)), "POST /api/identity fresh");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "POST /api/identity 200 OK");
    ASSERT_STR_CONTAINS(resp, "Set-Cookie: sp_id=id1.", "Set-Cookie sp_id=id1.* present");
    ASSERT_STR_CONTAINS(resp, "Max-Age=34560000; HttpOnly; SameSite=Lax", "cookie flags present");

    const char *sc = strstr(resp, "Set-Cookie: sp_id=");
    ASSERT_TRUE(sc != NULL, "found Set-Cookie header");
    char cookie_id[SH_IDENTITY_MAX_LEN + 1u] = "";
    if (sc) {
        sc += 18;
        size_t i = 0;
        while (sc[i] && sc[i] != ';' && sc[i] != '\r' && i + 1 < sizeof(cookie_id)) {
            cookie_id[i] = sc[i];
            i++;
        }
        cookie_id[i] = '\0';
    }

    ShKeyring id_ring, rc_ring;
    ASSERT_TRUE(sh_keyring_init(&id_ring, "k1", (const uint8_t *)ID_SECRET, strlen(ID_SECRET)),
                "verify id_ring init");
    ASSERT_TRUE(sh_keyring_init(&rc_ring, "r1", (const uint8_t *)RC_SECRET, strlen(RC_SECRET)),
                "verify rc_ring init");

    ShIdentity vid;
    ASSERT_TRUE(sh_identity_verify(&id_ring, cookie_id, strlen(cookie_id), test_now_ms(), &vid),
                "Set-Cookie sp_id verifies cleanly with sh_identity_verify");

    /* 2. Sending Cookie: sp_id=... preserves the same identity */
    char req2[1024];
    snprintf(req2, sizeof(req2),
             "POST /api/identity HTTP/1.1\r\n"
             "Host: localhost\r\n"
             "Cookie: sp_id=%s\r\n"
             "Content-Length: 2\r\n"
             "Connection: close\r\n\r\n{}", cookie_id);
    ASSERT_TRUE(http_raw_req(port, req2, resp, sizeof(resp)), "POST /api/identity with existing cookie");
    ASSERT_STR_CONTAINS(resp, vid.sub, "existing valid cookie preserves sub");

    /* 3. Play 1-round solo match -> capture m.receipt -> verify via sh_receipt_verify & WS rc.verify */
    TestWsClient c;
    char ws_extra[512];
    snprintf(ws_extra, sizeof(ws_extra), "Cookie: sp_id=%s\r\n", cookie_id);
    ASSERT_TRUE(ws_connect_with_extra_hdrs(&c, port, "/ws", ws_extra, NULL, 0),
                "WS connected with sp_id cookie");

    char msg[65536];
    ASSERT_TRUE(ws_send_text(&c, "{\"t\":\"hello\",\"playerId\":\"rcplayer\",\"rid\":1}"), "rc hello");
    ASSERT_TRUE(ws_recv_matching(&c, "\"t\":\"welcome\"", "\"rid\":1", msg, sizeof(msg), 16), "rc welcome");
    ASSERT_TRUE(ws_send_text(&c, "{\"t\":\"room.create\",\"mode\":\"solo\",\"difficulty\":\"normal\",\"capacity\":1}"),
                "rc room.create");
    ASSERT_TRUE(ws_recv_matching(&c, "\"t\":\"room.state\"", "\"inMatch\":false", msg, sizeof(msg), 16), "rc room.state");
    ASSERT_TRUE(ws_send_text(&c, "{\"t\":\"room.start\",\"maxRounds\":1,\"bossRound\":0,\"resultMs\":150,\"rid\":2}"),
                "rc room.start");
    ASSERT_TRUE(ws_recv_matching(&c, "\"t\":\"m.public\"", "\"phase\":\"INFO_CHECK\"", msg, sizeof(msg), 16), "rc INFO_CHECK");
    ASSERT_TRUE(ws_send_text(&c, "{\"t\":\"g.pickBand\",\"band\":0,\"rid\":3}"), "rc pickBand");
    ASSERT_TRUE(ws_recv_matching(&c, "\"t\":\"m.public\"", "\"phase\":\"SP_DRAFT\"", msg, sizeof(msg), 64), "rc SP_DRAFT");
    ASSERT_TRUE(ws_send_text(&c, "{\"t\":\"g.pickSp\",\"sp\":0,\"rid\":4}"), "rc pickSp");
    ASSERT_TRUE(ws_recv_matching(&c, "\"t\":\"m.public\"", "\"phase\":\"PREP\"", msg, sizeof(msg), 64), "rc PREP");
    ASSERT_TRUE(ws_send_text(&c, "{\"t\":\"g.speed\",\"speed\":4,\"rid\":5}"), "rc speed 4");
    ASSERT_TRUE(ws_send_text(&c, "{\"t\":\"g.ready\",\"rid\":6}"), "rc ready");

    char emitted_rc[SH_RECEIPT_MAX_LEN + 1u] = "";
    int64_t deadline = mono_us() + 20000000LL;
    while (mono_us() < deadline && emitted_rc[0] == '\0') {
        uint8_t op = 0;
        size_t len = 0;
        errno = 0;
        if (!ws_recv_frame(&c, &op, msg, sizeof(msg), &len)) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
            break;
        }
        if (op == SH_WS_OP_PING) {
            (void)ws_send_frame(&c, SH_WS_OP_PONG, msg, len);
            continue;
        }
        if (op == SH_WS_OP_TEXT && strstr(msg, "\"t\":\"m.receipt\"") != NULL) {
            (void)extract_json_str_field(msg, "rc", emitted_rc, sizeof(emitted_rc));
        }
    }
    ASSERT_TRUE(emitted_rc[0] != '\0' && strncmp(emitted_rc, "rc1.", 4) == 0,
                "match emitted signed m.receipt (rc1.*)");

    ShReceipt parsed_rc;
    ASSERT_TRUE(sh_receipt_verify(&rc_ring, emitted_rc, strlen(emitted_rc), test_now_ms(), &parsed_rc),
                "m.receipt verifies cleanly with sh_receipt_verify");
    ASSERT_TRUE(strcmp(parsed_rc.sub, vid.sub) == 0,
                "m.receipt sub matches player's signed identity cookie sub");

    /* WS rc.verify with valid receipt -> valid:true */
    char vcmd[512];
    snprintf(vcmd, sizeof(vcmd), "{\"t\":\"rc.verify\",\"rid\":501,\"receipt\":\"%s\"}", emitted_rc);
    ASSERT_TRUE(ws_send_text(&c, vcmd), "send rc.verify valid");
    ASSERT_TRUE(ws_recv_matching(&c, "\"t\":\"ok\"", "\"rid\":501", msg, sizeof(msg), 32), "recv rc.verify valid ok");
    ASSERT_STR_CONTAINS(msg, "\"valid\":true", "rc.verify returns valid:true for authentic receipt");

    /* WS rc.verify with tampered receipt -> valid:false */
    char tampered_rc[SH_RECEIPT_MAX_LEN + 1u];
    snprintf(tampered_rc, sizeof(tampered_rc), "%s", emitted_rc);
    size_t rlen = strlen(tampered_rc);
    if (rlen > 4) tampered_rc[rlen - 3] = (tampered_rc[rlen - 3] == 'A') ? 'B' : 'A';
    snprintf(vcmd, sizeof(vcmd), "{\"t\":\"rc.verify\",\"rid\":502,\"receipt\":\"%s\"}", tampered_rc);
    ASSERT_TRUE(ws_send_text(&c, vcmd), "send rc.verify tampered");
    ASSERT_TRUE(ws_recv_matching(&c, "\"t\":\"ok\"", "\"rid\":502", msg, sizeof(msg), 32), "recv rc.verify tampered ok");
    ASSERT_STR_CONTAINS(msg, "\"valid\":false", "rc.verify returns valid:false for tampered receipt");

    ws_close(&c);
    sh_server_stop(srv);
    pthread_join(th, NULL);
    sh_server_destroy(srv);
}

/* 9.7 Disk Persistence Checkpoint Round-Trip */
static void test_prod_disk_checkpoint_roundtrip(void) {
    char pdir_tpl[] = "/tmp/sh_srv_persist_XXXXXX";
    char *pdir = mkdtemp(pdir_tpl);
    ASSERT_TRUE(pdir != NULL, "created temp persist dir");
    if (!pdir) return;

    ShServerConfig cfg;
    sh_server_config_default(&cfg);
    cfg.port = 0;
    cfg.bind_loopback = true;
    cfg.disk_persist_dir = pdir;
    cfg.match_tick_ms = 10;
    cfg.max_conns = 64;

    ShServer *srv = sh_server_create(&cfg);
    ASSERT_TRUE(srv != NULL && sh_server_listen(srv) == 0, "persist server started");
    uint16_t port = sh_server_port(srv);
    pthread_t th;
    ASSERT_EQ_INT(pthread_create(&th, NULL, server_thread_fn, srv), 0, "persist thread");

    char http_buf[4096];
    ASSERT_TRUE(http_get(port, "/healthz", http_buf, sizeof(http_buf)), "persist GET /healthz");
    ASSERT_STR_CONTAINS(http_buf, "\"persistBackend\":\"disk\"", "/healthz reports persistBackend:disk");

    TestWsClient c;
    char msg[65536];
    ASSERT_TRUE(ws_connect(&c, port, "/ws", NULL, "sp.plain", NULL, 0), "persist WS connected");
    ASSERT_TRUE(ws_send_text(&c, "{\"t\":\"hello\",\"playerId\":\"cp1\",\"rid\":1}"), "cp hello");
    ASSERT_TRUE(ws_recv_matching(&c, "\"t\":\"welcome\"", "\"rid\":1", msg, sizeof(msg), 16), "cp welcome");
    ASSERT_TRUE(ws_send_text(&c, "{\"t\":\"room.create\",\"mode\":\"solo\",\"difficulty\":\"normal\",\"capacity\":1}"),
                "cp room.create");
    ASSERT_TRUE(ws_recv_matching(&c, "\"t\":\"room.state\"", "\"inMatch\":false", msg, sizeof(msg), 16), "cp room.state");
    ASSERT_TRUE(ws_send_text(&c, "{\"t\":\"room.start\",\"maxRounds\":1,\"bossRound\":0,\"rid\":2}"), "cp room.start");
    ASSERT_TRUE(ws_recv_matching(&c, "\"t\":\"ok\"", "\"rid\":2", msg, sizeof(msg), 16), "cp room.start ok");
    uint32_t match_id = 0u;
    ASSERT_TRUE(extract_json_u32_field(msg, "matchId", &match_id) && match_id > 0u, "extracted matchId");
    ASSERT_TRUE(ws_recv_matching(&c, "\"t\":\"m.public\"", "\"phase\":\"INFO_CHECK\"", msg, sizeof(msg), 16), "cp INFO_CHECK");
    ASSERT_TRUE(ws_send_text(&c, "{\"t\":\"g.pickBand\",\"band\":0,\"rid\":3}"), "cp pickBand");
    ASSERT_TRUE(ws_recv_matching(&c, "\"t\":\"m.public\"", "\"phase\":\"SP_DRAFT\"", msg, sizeof(msg), 64), "cp SP_DRAFT");
    ASSERT_TRUE(ws_send_text(&c, "{\"t\":\"g.pickSp\",\"sp\":0,\"rid\":4}"), "cp pickSp");
    ASSERT_TRUE(ws_recv_matching(&c, "\"t\":\"m.public\"", "\"phase\":\"PREP\"", msg, sizeof(msg), 64), "cp PREP");

    /* Give the reactor 1 match tick (15 ms) to persist the PREP checkpoint */
    struct timespec wait_ts = { 0, 25000000L };
    nanosleep(&wait_ts, NULL);

    /* Load the saved CRC-32 checkpoint directly from disk via ShPersister */
    ShPersisterConfig pcfg;
    sh_persister_config_default(&pcfg);
    pcfg.disk_dir = pdir;
    ShPersister *reader = sh_persister_create(&pcfg);
    ASSERT_TRUE(reader != NULL, "created reader ShPersister");

    char cp_id[48];
    snprintf(cp_id, sizeof(cp_id), "m%u", match_id);
    uint8_t *cp_data = NULL;
    size_t cp_len = 0u;
    ASSERT_EQ_INT(sh_persister_load_checkpoint(reader, cp_id, &cp_data, &cp_len),
                  SH_PERSIST_OK, "sh_persister_load_checkpoint found PREP checkpoint on disk");
    ASSERT_TRUE(cp_data != NULL && cp_len > 16u, "checkpoint payload non-empty");

    /* Verify CRC-32 & restore into a fresh ShLiveMatch */
    if (cp_data && cp_len > 0u) {
        ShMatchCatalog cat;
        sh_match_catalog_default(&cat);
        cat.num_bonds = 4;
        cat.num_chess = 12;
        for (int32_t i = 0; i < 12; i++) {
            cat.chess[i].tier = (uint8_t)((i / 2) + 1);
            cat.chess[i].price = 2u;
            cat.chess[i].sell_price = 1u;
            cat.chess[i].elite_sell = 4u;
            cat.chess[i].pool_copies = 12u;
            cat.chess[i].merge_count = 3u;
        }
        ShLiveMatchConfig rcfg;
        sh_live_match_config_default(&rcfg);
        rcfg.catalog = &cat;
        ShLiveMatch *restored = (ShLiveMatch *)calloc(1, sizeof(ShLiveMatch));
        ASSERT_TRUE(restored != NULL, "allocated restored ShLiveMatch");
        if (restored) {
            ShLiveErr lerr = sh_live_match_checkpoint_load(restored, &rcfg, cp_data, cp_len);
            ASSERT_EQ_INT(lerr, SH_LIVE_OK, "sh_live_match_checkpoint_load verified CRC-32 & restored cleanly");
            ASSERT_EQ_INT(restored->phase, SH_PHASE_PREP, "restored match phase is SH_PHASE_PREP");
            ASSERT_EQ_INT(restored->round, 1, "restored match round is 1");
            ASSERT_EQ_INT(restored->cfg.match_id, match_id, "restored match_id matches");
            sh_live_match_deinit(restored);
            free(restored);
        }
        sh_persist_free(cp_data);
    }

    sh_persister_destroy(reader);
    ws_close(&c);
    sh_server_stop(srv);
    pthread_join(th, NULL);
    sh_server_destroy(srv);

    remove_dir_recursive_shallow(pdir);
}

/* =========================================================================
 * Test 16: Live Protocol Parity (welcome, room.*, state.resync, error wire,
 *          official round counts, HTTP 404 MIME & symlinked static assets)
 * ========================================================================= */

static void test_s1_protocol_and_http_parity(void) {
    printf("  [16] Protocol parity (welcome, room.*, state.resync, error wire, rounds, HTTP MIME/symlink)...\n");

    char root_dir[256];
    char pub_dir[300];
    char ext_assets[300];
    char link_assets[320];
    char fpath[360];
    snprintf(root_dir, sizeof(root_dir), "/tmp/sh_s1_test_%d", (int)getpid());
    snprintf(pub_dir, sizeof(pub_dir), "%s/public", root_dir);
    snprintf(ext_assets, sizeof(ext_assets), "%s/ext_assets", root_dir);
    snprintf(link_assets, sizeof(link_assets), "%s/assets", pub_dir);
    mkdir(root_dir, 0755);
    mkdir(pub_dir, 0755);
    mkdir(ext_assets, 0755);
    snprintf(fpath, sizeof(fpath), "%s/badge.png", ext_assets);
    write_test_file(fpath, "PNGDATA");
    unlink(link_assets);
    ASSERT_EQ_INT(symlink(ext_assets, link_assets), 0, "created symlinked public/assets");

    ShServerConfig cfg;
    sh_server_config_default(&cfg);
    cfg.port = 0;
    cfg.bind_loopback = true;
    cfg.public_dir = pub_dir;
    cfg.disable_rate_limit = true;
    cfg.max_conns = 128;

    ShServer *srv = sh_server_create(&cfg);
    ASSERT_TRUE(srv != NULL && sh_server_listen(srv) == 0, "s1 server listening");
    uint16_t port = sh_server_port(srv);
    pthread_t th;
    ASSERT_EQ_INT(pthread_create(&th, NULL, server_thread_fn, srv), 0, "s1 server thread");

    /* 1. HTTP 404 MIME for non-API path (/fonts/fonts.css) -> text/plain; charset=utf-8 */
    char resp[4096];
    ASSERT_TRUE(http_get(port, "/fonts/fonts.css", resp, sizeof(resp)), "GET /fonts/fonts.css");
    ASSERT_STR_CONTAINS(resp, "404 Not Found", "missing /fonts/fonts.css returns 404");
    ASSERT_STR_CONTAINS(resp, "Content-Type: text/plain; charset=utf-8", "404 uses text/plain MIME");
    ASSERT_TRUE(strstr(resp, "application/json") == NULL, "404 does NOT use application/json");

    /* 2. Symlinked /assets/badge.png returns 200 OK (no false-positive 403) */
    ASSERT_TRUE(http_get(port, "/assets/badge.png", resp, sizeof(resp)), "GET symlinked /assets/badge.png");
    ASSERT_STR_CONTAINS(resp, "HTTP/1.1 200 OK", "symlinked /assets/badge.png returns 200 OK");
    ASSERT_STR_CONTAINS(resp, "image/png", "symlinked asset PNG MIME");
    ASSERT_STR_CONTAINS(resp, "PNGDATA", "symlinked asset body");

    /* 3. Traversal still strictly blocked with 403 */
    ASSERT_TRUE(http_get(port, "/assets/../../etc/passwd", resp, sizeof(resp)), "GET /assets traversal");
    ASSERT_STR_CONTAINS(resp, "403 Forbidden", "traversal under /assets blocked 403");

    /* 4. WebSocket welcome, room.*, error wire, official round counts, state.resync */
    TestWsClient c1, c2, c3;
    char msg[65536];
    ASSERT_TRUE(ws_connect(&c1, port, "/ws", NULL, "sp.plain", NULL, 0), "s1 c1 connected");
    ASSERT_TRUE(ws_connect(&c2, port, "/ws", NULL, "sp.plain", NULL, 0), "s1 c2 connected");
    ASSERT_TRUE(ws_connect(&c3, port, "/ws", NULL, "sp.plain", NULL, 0), "s1 c3 connected");

    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"hello\",\"rid\":1,\"playerId\":\"s1_h\",\"name\":\"Host\"}"), "c1 hello");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"welcome\"", "\"rid\":1", msg, sizeof(msg), 8), "c1 welcome");
    ASSERT_STR_CONTAINS(msg, "\"content\":{\"vanilla\":\"", "welcome content.vanilla");
    ASSERT_STR_CONTAINS(msg, "\"queueRules\":[\"standard\",\"experimental\",\"custom\"]", "welcome queueRules");
    /* Verify diyKitted has > 100 entries */
    const char *dk = strstr(msg, "\"diyKitted\":[");
    ASSERT_TRUE(dk != NULL, "welcome has diyKitted");
    int dk_count = 0;
    if (dk) {
        const char *p = dk + 13;
        while (*p && *p != ']') {
            if (*p == ',') dk_count++;
            p++;
        }
        if (dk[13] == '"') dk_count++;
    }
    ASSERT_TRUE(dk_count > 100, "welcome diyKitted has > 100 entries");

    ASSERT_TRUE(ws_send_text(&c2, "{\"t\":\"hello\",\"rid\":2,\"playerId\":\"s1_p2\",\"name\":\"P2\"}"), "c2 hello");
    ASSERT_TRUE(ws_recv_matching(&c2, "\"t\":\"welcome\"", "\"rid\":2", msg, sizeof(msg), 8), "c2 welcome");
    ASSERT_TRUE(ws_send_text(&c3, "{\"t\":\"hello\",\"rid\":3,\"playerId\":\"s1_sp\",\"name\":\"Spec\"}"), "c3 hello");
    ASSERT_TRUE(ws_recv_matching(&c3, "\"t\":\"welcome\"", "\"rid\":3", msg, sizeof(msg), 8), "c3 welcome");

    /* Create coop room -> verify room.state schema */
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.create\",\"rid\":10,\"mode\":\"coop\",\"difficulty\":\"NORMAL\"}"),
                "c1 room.create");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"room.state\"", "\"difficulty\":\"NORMAL\"", msg, sizeof(msg), 8),
                "room.state has difficulty NORMAL");
    ASSERT_TRUE(strstr(msg, "\"version\":\"act2autochess\"") == NULL, "default vanilla room.state omits version");
    ASSERT_STR_CONTAINS(msg, "\"content\":{\"cs\":\"", "room.state has content");
    char code[16];
    ASSERT_TRUE(extract_json_str_field(msg, "code", code, sizeof(code)) && strlen(code) == 4u, "extracted room code");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":10", msg, sizeof(msg), 8), "room.create ok");

    /* room.setDifficulty -> FUNNY */
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.setDifficulty\",\"rid\":11,\"difficulty\":\"FUNNY\"}"),
                "c1 room.setDifficulty FUNNY");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"room.state\"", "\"difficulty\":\"FUNNY\"", msg, sizeof(msg), 8),
                "room.state updated difficulty to FUNNY");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":11", msg, sizeof(msg), 8), "setDifficulty ok");

    /* room.setAiPicksLast, room.setAiTakeover, room.addBot + room.setBotBand */
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.setAiPicksLast\",\"rid\":12,\"on\":false}"), "setAiPicksLast");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"room.state\"", "\"aiPicksLast\":false", msg, sizeof(msg), 8),
                "aiPicksLast updated");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":12", msg, sizeof(msg), 8), "setAiPicksLast ok");

    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.setAiTakeover\",\"rid\":13,\"on\":true}"), "setAiTakeover");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"room.state\"", "\"aiTakeoverEnabled\":true", msg, sizeof(msg), 8),
                "aiTakeover updated");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":13", msg, sizeof(msg), 8), "setAiTakeover ok");

    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.addBot\",\"rid\":14}"), "addBot");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":14", msg, sizeof(msg), 8), "addBot ok");
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.setBotBand\",\"rid\":15,\"seat\":1,\"bandId\":\"band_yan\"}"),
                "setBotBand");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"room.state\"", "\"band\":\"band_yan\"", msg, sizeof(msg), 8),
                "setBotBand updated room.state");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":15", msg, sizeof(msg), 8), "setBotBand ok");

    /* room.voteRevival -> t:"error", code:"BAD_MSG" (no ERR. prefix!) */
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.voteRevival\",\"rid\":16,\"vote\":true}"), "voteRevival");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"error\"", "\"code\":\"BAD_MSG\"", msg, sizeof(msg), 8),
                "voteRevival returns t:error BAD_MSG");
    ASSERT_TRUE(strstr(msg, "ERR.") == NULL, "error code has NO ERR. prefix");

    /* room.join c2 + room.kick c2, room.spectate c3 + room.removeSpectator c3 */
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "{\"t\":\"room.join\",\"rid\":17,\"code\":\"%s\"}", code);
    ASSERT_TRUE(ws_send_text(&c2, cmd), "c2 room.join");
    ASSERT_TRUE(ws_recv_matching(&c2, "\"t\":\"ok\"", "\"rid\":17", msg, sizeof(msg), 8), "c2 join ok");
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.kick\",\"rid\":18,\"seat\":2,\"playerId\":\"s1_p2\"}"), "c1 kick c2");
    ASSERT_TRUE(ws_recv_matching(&c2, "\"t\":\"room.closed\"", "\"reason\":\"kicked\"", msg, sizeof(msg), 8),
                "c2 recv room.closed kicked");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":18", msg, sizeof(msg), 8), "c1 kick ok");

    snprintf(cmd, sizeof(cmd), "{\"t\":\"room.spectate\",\"rid\":19,\"code\":\"%s\"}", code);
    ASSERT_TRUE(ws_send_text(&c3, cmd), "c3 spectate");
    ASSERT_TRUE(ws_recv_matching(&c3, "\"t\":\"ok\"", "\"rid\":19", msg, sizeof(msg), 8), "c3 spectate ok");
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.removeSpectator\",\"rid\":20,\"playerId\":\"s1_sp\"}"),
                "c1 removeSpectator");
    ASSERT_TRUE(ws_recv_matching(&c3, "\"t\":\"room.closed\"", "\"reason\":\"kicked\"", msg, sizeof(msg), 8),
                "c3 recv room.closed kicked");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":20", msg, sizeof(msg), 8), "c1 removeSpectator ok");

    /* room.setMode -> solo, room.setSoloUnlimited -> true, room.elo, room.setPlugins, room.proposeVersion */
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.setMode\",\"rid\":21,\"mode\":\"solo\"}"), "c1 setMode solo");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"room.state\"", "\"mode\":\"solo\"", msg, sizeof(msg), 8),
                "setMode solo updated room.state");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":21", msg, sizeof(msg), 8), "setMode ok");

    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.setSoloUnlimited\",\"rid\":22,\"on\":true}"), "setSoloUnlimited");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"room.state\"", "\"soloUnlimited\":true", msg, sizeof(msg), 8),
                "soloUnlimited updated");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":22", msg, sizeof(msg), 8), "setSoloUnlimited ok");

    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.elo\",\"rid\":23,\"rec\":{},\"rc\":[]}"), "room.elo");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":23", msg, sizeof(msg), 8), "room.elo ok");

    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.setPlugins\",\"rid\":24,\"plugins\":[]}"), "room.setPlugins []");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":24", msg, sizeof(msg), 8), "room.setPlugins [] ok");

    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.proposeVersion\",\"rid\":25,\"version\":\"act2autochess\"}"),
                "proposeVersion same");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"error\"", "\"code\":\"ALREADY\"", msg, sizeof(msg), 8),
                "proposeVersion same -> ALREADY");

    /* g.buy outside match -> WRONG_PHASE (t:error, no ERR.) */
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"g.buy\",\"slot\":0,\"rid\":26}"), "g.buy outside match");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"error\"", "\"code\":\"WRONG_PHASE\"", msg, sizeof(msg), 8),
                "g.buy outside match -> t:error WRONG_PHASE");
    ASSERT_TRUE(strstr(msg, "ERR.") == NULL, "WRONG_PHASE has no ERR. prefix");

    /* room.start in FUNNY -> official maxRounds == 9! */
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"room.start\",\"rid\":30}"), "room.start FUNNY (no maxRounds override)");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"m.public\"", "\"maxRounds\":9", msg, sizeof(msg), 16),
                "FUNNY room.start sets official maxRounds=9");
    ASSERT_STR_CONTAINS(msg, "\"difficulty\":\"FUNNY\"", "m.public difficulty=FUNNY");
    ASSERT_STR_CONTAINS(msg, "\"modeId\":\"mode_single_funny\"", "m.public modeId=mode_single_funny");

    /* state.resync in match -> re-sends room.state + m.public + m.private */
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"state.resync\",\"rid\":31}"), "state.resync in match");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"room.state\"", "\"inMatch\":true", msg, sizeof(msg), 16),
                "state.resync sent room.state");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"m.public\"", "\"maxRounds\":9", msg, sizeof(msg), 16),
                "state.resync sent m.public");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"m.private\"", "\"seat\":0", msg, sizeof(msg), 16),
                "state.resync sent m.private");

    /* Second client creates NORMAL room -> room.start sets official maxRounds == 14! */
    ASSERT_TRUE(ws_send_text(&c2, "{\"t\":\"room.create\",\"rid\":40,\"mode\":\"solo\",\"difficulty\":\"NORMAL\"}"),
                "c2 room.create solo NORMAL");
    ASSERT_TRUE(ws_recv_matching(&c2, "\"t\":\"ok\"", "\"rid\":40", msg, sizeof(msg), 8), "c2 create ok");
    ASSERT_TRUE(ws_send_text(&c2, "{\"t\":\"room.start\",\"rid\":41}"), "c2 room.start NORMAL");
    ASSERT_TRUE(ws_recv_matching(&c2, "\"t\":\"m.public\"", "\"maxRounds\":14", msg, sizeof(msg), 16),
                "NORMAL room.start sets official maxRounds=14");
    ASSERT_STR_CONTAINS(msg, "\"difficulty\":\"NORMAL\"", "m.public difficulty=NORMAL");
    ASSERT_STR_CONTAINS(msg, "\"modeId\":\"mode_single_normal\"", "m.public modeId=mode_single_normal");

    ws_close(&c1);
    ws_close(&c2);
    ws_close(&c3);
    sh_server_stop(srv);
    pthread_join(th, NULL);
    sh_server_destroy(srv);

    unlink(link_assets);
    snprintf(fpath, sizeof(fpath), "%s/badge.png", ext_assets);
    unlink(fpath);
    rmdir(ext_assets);
    rmdir(pub_dir);
    rmdir(root_dir);
}

static void test_v041_and_upstream_compat_checks(void) {
    printf("  [17] v0.4.1 & upstream compat (maxSpectators, room.card, validation, capacity-3, kick, queue string IDs)...\n");

    ShServerConfig cfg;
    sh_server_config_default(&cfg);
    cfg.port = 0;
    cfg.bind_loopback = true;
    cfg.disable_rate_limit = true;
    cfg.max_conns = 128;
    cfg.worker_threads = 2;
    cfg.has_lobby_caps = true;
    cfg.lobby_caps.max_spectators = 2u;

    ShServer *srv = sh_server_create(&cfg);
    ASSERT_TRUE(srv != NULL && sh_server_listen(srv) == 0, "v041 server listening");
    uint16_t port = sh_server_port(srv);

    pthread_t th;
    ASSERT_EQ_INT(pthread_create(&th, NULL, server_thread_fn, srv), 0, "v041 server thread started");
    usleep(20000);

    TestWsClient host, leg, p2, s1, s2, s3;
    char hdr[512], msg[16384];
    ASSERT_TRUE(ws_connect(&host, port, "/ws", NULL, "sp.plain", hdr, sizeof(hdr)), "host connected");
    ASSERT_TRUE(ws_connect(&leg, port, "/ws", NULL, "sp.plain", hdr, sizeof(hdr)), "legacy connected");
    ASSERT_TRUE(ws_connect(&p2, port, "/ws", NULL, "sp.plain", hdr, sizeof(hdr)), "p2 connected");

    /* 1. welcome succeeds (default maxSpectators=2 is omitted per upstream default guard) */
    ASSERT_TRUE(ws_send_text(&host, "{\"t\":\"hello\",\"playerId\":\"vh\",\"name\":\"VHost\",\"playerCapacityVersion\":\"capacity-3\",\"rid\":1}"), "host hello");
    ASSERT_TRUE(ws_recv_matching(&host, "\"t\":\"welcome\"", "\"rid\":1", msg, sizeof(msg), 6), "host welcome ok");

    ASSERT_TRUE(ws_send_text(&leg, "{\"t\":\"hello\",\"playerId\":\"vl\",\"name\":\"VLegacy\",\"rid\":1}"), "legacy hello");
    ASSERT_TRUE(ws_recv_matching(&leg, "\"t\":\"welcome\"", NULL, msg, sizeof(msg), 6), "legacy welcome");

    ASSERT_TRUE(ws_send_text(&p2, "{\"t\":\"hello\",\"playerId\":\"vp2\",\"name\":\"VP2\",\"playerCapacityVersion\":\"capacity-3\",\"rid\":1}"), "p2 hello");
    ASSERT_TRUE(ws_recv_matching(&p2, "\"t\":\"welcome\"", NULL, msg, sizeof(msg), 6), "p2 welcome");

    /* 2. Strict validation on room.loadout / ownership / diy / skins / card */
    ASSERT_TRUE(ws_send_text(&host, "{\"t\":\"room.loadout\",\"entries\":123,\"rid\":2}"), "bad loadout");
    ASSERT_TRUE(ws_recv_matching(&host, "\"t\":\"error\"", "\"code\":\"BAD_MSG\"", msg, sizeof(msg), 6), "bad loadout -> BAD_MSG");
    ASSERT_TRUE(ws_send_text(&host, "{\"t\":\"room.ownership\",\"notOwned\":{},\"rid\":3}"), "bad ownership");
    ASSERT_TRUE(ws_recv_matching(&host, "\"t\":\"error\"", "\"code\":\"BAD_MSG\"", msg, sizeof(msg), 6), "bad ownership -> BAD_MSG");
    ASSERT_TRUE(ws_send_text(&host, "{\"t\":\"room.diy\",\"picks\":[],\"rid\":4}"), "bad diy");
    ASSERT_TRUE(ws_recv_matching(&host, "\"t\":\"error\"", "\"code\":\"BAD_MSG\"", msg, sizeof(msg), 6), "bad diy -> BAD_MSG");
    ASSERT_TRUE(ws_send_text(&host, "{\"t\":\"room.skins\",\"choices\":[],\"rid\":5}"), "bad skins");
    ASSERT_TRUE(ws_recv_matching(&host, "\"t\":\"error\"", "\"code\":\"BAD_MSG\"", msg, sizeof(msg), 6), "bad skins -> BAD_MSG");
    ASSERT_TRUE(ws_send_text(&host, "{\"t\":\"room.card\",\"charId\":\"not_a_char\",\"rid\":6}"), "bad card");
    ASSERT_TRUE(ws_recv_matching(&host, "\"t\":\"error\"", "\"code\":\"BAD_MSG\"", msg, sizeof(msg), 6), "bad card -> BAD_MSG");

    /* 3. Valid room.card persists into room.state seats[0].card */
    ASSERT_TRUE(ws_send_text(&host, "{\"t\":\"room.card\",\"charId\":\"char_002_amiya\",\"trophies\":9,\"rid\":7}"), "good card");
    ASSERT_TRUE(ws_recv_matching(&host, "\"t\":\"ok\"", "\"rid\":7", msg, sizeof(msg), 6), "good card ok");

    /* 4. Legacy client rejected from creating 8p room; capable client succeeds & emits card + maxSpectators:2 */
    ASSERT_TRUE(ws_send_text(&leg, "{\"t\":\"room.create\",\"mode\":\"coop\",\"difficulty\":\"NORMAL\",\"experimental\":{\"playerCapacity\":8},\"rid\":8}"), "legacy 8p create");
    ASSERT_TRUE(ws_recv_matching(&leg, "\"t\":\"error\"", "\"code\":\"BAD_MSG\"", msg, sizeof(msg), 6), "legacy 8p create -> BAD_MSG");

    ASSERT_TRUE(ws_send_text(&host, "{\"t\":\"room.create\",\"mode\":\"coop\",\"difficulty\":\"NORMAL\",\"experimental\":{\"playerCapacity\":8},\"rid\":9}"), "host 8p create");
    ASSERT_TRUE(ws_recv_matching(&host, "\"t\":\"room.state\"", "\"playerCapacity\":8", msg, sizeof(msg), 8), "8p room.state created");
    ASSERT_STR_CONTAINS(msg, "\"card\":{\"charId\":\"char_002_amiya\",\"trophies\":9}", "room.state echoes seats[0].card");

    char code[8] = "";
    ASSERT_TRUE(extract_json_str_field(msg, "code", code, sizeof(code)) && strlen(code) == 4u, "extracted 8p code");

    /* 5. Legacy client rejected from joining AND spectating 8p room */
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "{\"t\":\"room.join\",\"code\":\"%s\",\"rid\":10}", code);
    ASSERT_TRUE(ws_send_text(&leg, cmd), "legacy join 8p");
    ASSERT_TRUE(ws_recv_matching(&leg, "\"t\":\"error\"", "\"code\":\"BAD_MSG\"", msg, sizeof(msg), 6), "legacy join 8p -> BAD_MSG");

    snprintf(cmd, sizeof(cmd), "{\"t\":\"room.spectate\",\"code\":\"%s\",\"rid\":11}", code);
    ASSERT_TRUE(ws_send_text(&leg, cmd), "legacy spectate 8p");
    ASSERT_TRUE(ws_recv_matching(&leg, "\"t\":\"error\"", "\"code\":\"BAD_MSG\"", msg, sizeof(msg), 6), "legacy spectate 8p -> BAD_MSG");

    /* 6. Capable p2 joins; room.kick rejects self-kick and stale playerId, succeeds on matching playerId */
    snprintf(cmd, sizeof(cmd), "{\"t\":\"room.join\",\"code\":\"%s\",\"rid\":12}", code);
    ASSERT_TRUE(ws_send_text(&p2, cmd), "p2 join 8p");
    ASSERT_TRUE(ws_recv_matching(&p2, "\"t\":\"ok\"", "\"rid\":12", msg, sizeof(msg), 8), "p2 join ok");

    ASSERT_TRUE(ws_send_text(&host, "{\"t\":\"room.kick\",\"seat\":0,\"playerId\":\"vh\",\"rid\":13}"), "self kick");
    ASSERT_TRUE(ws_recv_matching(&host, "\"t\":\"error\"", "\"code\":\"BAD_TARGET\"", msg, sizeof(msg), 8), "self kick -> BAD_TARGET");
    ASSERT_TRUE(ws_send_text(&host, "{\"t\":\"room.kick\",\"seat\":1,\"playerId\":\"wrong_id\",\"rid\":14}"), "stale kick");
    ASSERT_TRUE(ws_recv_matching(&host, "\"t\":\"error\"", "\"code\":\"BAD_TARGET\"", msg, sizeof(msg), 8), "stale kick -> BAD_TARGET");

    /* 7. room.setBotBand rejects numeric bandId */
    ASSERT_TRUE(ws_send_text(&host, "{\"t\":\"room.addBot\",\"rid\":15}"), "addBot");
    ASSERT_TRUE(ws_recv_matching(&host, "\"t\":\"ok\"", "\"rid\":15", msg, sizeof(msg), 8), "addBot ok");
    ASSERT_TRUE(ws_send_text(&host, "{\"t\":\"room.setBotBand\",\"seat\":2,\"bandId\":42,\"rid\":16}"), "bad bot band");
    ASSERT_TRUE(ws_recv_matching(&host, "\"t\":\"error\"", "\"code\":\"BAD_MSG\"", msg, sizeof(msg), 8), "bad bot band -> BAD_MSG");

    /* 8. maxSpectators=2 admits 2 spectators and rejects 3rd with ROOM_FULL */
    ASSERT_TRUE(ws_connect(&s1, port, "/ws", NULL, "sp.plain", hdr, sizeof(hdr)), "s1 connected");
    ASSERT_TRUE(ws_connect(&s2, port, "/ws", NULL, "sp.plain", hdr, sizeof(hdr)), "s2 connected");
    ASSERT_TRUE(ws_connect(&s3, port, "/ws", NULL, "sp.plain", hdr, sizeof(hdr)), "s3 connected");
    ASSERT_TRUE(ws_send_text(&s1, "{\"t\":\"hello\",\"playerId\":\"vs1\",\"name\":\"S1\",\"playerCapacityVersion\":\"capacity-3\"}"), "s1 hello");
    ASSERT_TRUE(ws_recv_matching(&s1, "\"t\":\"welcome\"", NULL, msg, sizeof(msg), 6), "s1 welcome");
    ASSERT_TRUE(ws_send_text(&s2, "{\"t\":\"hello\",\"playerId\":\"vs2\",\"name\":\"S2\",\"playerCapacityVersion\":\"capacity-3\"}"), "s2 hello");
    ASSERT_TRUE(ws_recv_matching(&s2, "\"t\":\"welcome\"", NULL, msg, sizeof(msg), 6), "s2 welcome");
    ASSERT_TRUE(ws_send_text(&s3, "{\"t\":\"hello\",\"playerId\":\"vs3\",\"name\":\"S3\",\"playerCapacityVersion\":\"capacity-3\"}"), "s3 hello");
    ASSERT_TRUE(ws_recv_matching(&s3, "\"t\":\"welcome\"", NULL, msg, sizeof(msg), 6), "s3 welcome");

    snprintf(cmd, sizeof(cmd), "{\"t\":\"room.spectate\",\"code\":\"%s\",\"rid\":20}", code);
    ASSERT_TRUE(ws_send_text(&s1, cmd), "s1 spectate");
    ASSERT_TRUE(ws_recv_matching(&s1, "\"t\":\"ok\"", "\"rid\":20", msg, sizeof(msg), 8), "s1 spectate ok");
    snprintf(cmd, sizeof(cmd), "{\"t\":\"room.spectate\",\"code\":\"%s\",\"rid\":21}", code);
    ASSERT_TRUE(ws_send_text(&s2, cmd), "s2 spectate");
    ASSERT_TRUE(ws_recv_matching(&s2, "\"t\":\"ok\"", "\"rid\":21", msg, sizeof(msg), 8), "s2 spectate ok");
    snprintf(cmd, sizeof(cmd), "{\"t\":\"room.spectate\",\"code\":\"%s\",\"rid\":22}", code);
    ASSERT_TRUE(ws_send_text(&s3, cmd), "s3 spectate");
    ASSERT_TRUE(ws_recv_matching(&s3, "\"t\":\"error\"", "\"code\":\"ROOM_FULL\"", msg, sizeof(msg), 8), "3rd spectator -> ROOM_FULL");

    ws_close(&s1); ws_close(&s2); ws_close(&s3);
    ws_close(&p2); ws_close(&leg); ws_close(&host);
    sh_server_stop(srv);
    pthread_join(th, NULL);
    sh_server_destroy(srv);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);

    printf("Running sh_server pure-C23 epoll WebSocket + HTTP + Deflate + Lobby + LiveMatch E2E tests...\n");
    test_sha1_and_rfc6455_vector();
    test_http_and_static_server();
    test_ws_lobby_and_matchmaker_e2e();
    test_64_client_1000_msg_throughput_and_fd_leaks();
    test_browser_http_routes_and_roles();
    test_browser_ws_boot_protocol();
    test_rfc7692_permessage_deflate();
    run_live_zero_node_match_e2e(NULL, "synthetic");

    test_prod_multirole_healthz();
    test_prod_signed_rpc_and_replay();
    test_prod_gamenode_prepare_and_bind();
    test_prod_coordinator_cluster_link();
    test_prod_online_limit_hot_reload();
    test_prod_identity_and_receipts();
    test_prod_disk_checkpoint_roundtrip();
    test_s1_protocol_and_http_parity();
    test_v041_and_upstream_compat_checks();

    const char *sp_data_dir = getenv("SP_DATA_DIR");
    if (sp_data_dir && sp_data_dir[0] != '\0') {
        run_live_zero_node_match_e2e(sp_data_dir, "data-dir");
    }

    printf("Summary: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
