#define _GNU_SOURCE

#include "stronghold/sh_server.h"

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

static bool http_get(uint16_t port, const char *path, char *out, size_t cap) {
    int fd = tcp_connect_loopback(port);
    if (fd < 0) return false;
    char req[512];
    int n = snprintf(req, sizeof(req),
                     "GET %s HTTP/1.1\r\n"
                     "Host: localhost\r\n"
                     "Connection: close\r\n"
                     "\r\n",
                     path);
    bool ok = write_all(fd, req, (size_t)n) && read_http_full(fd, out, cap) > 0;
    close(fd);
    return ok;
}

typedef struct TestWsClient {
    int      fd;
    uint8_t  rx[65536];
    size_t   rx_len;
    uint32_t mask_seq;
} TestWsClient;

static bool ws_connect(
    TestWsClient *c, uint16_t port, const char *path,
    const char *ws_key, const char *proto_hdr, char *out_hdr, size_t out_hdr_cap)
{
    memset(c, 0, sizeof(*c));
    c->fd = tcp_connect_loopback(port);
    c->mask_seq = 0x13579BDFu;
    if (c->fd < 0) return false;

    const char *key = ws_key ? ws_key : "dGhlIHNhbXBsZSBub25jZQ==";
    char req[1024];
    int n = 0;
    if (proto_hdr) {
        n = snprintf(req, sizeof(req),
                     "GET %s HTTP/1.1\r\n"
                     "Host: localhost\r\n"
                     "Upgrade: websocket\r\n"
                     "Connection: Upgrade\r\n"
                     "Sec-WebSocket-Key: %s\r\n"
                     "Sec-WebSocket-Version: 13\r\n"
                     "Sec-WebSocket-Protocol: %s\r\n"
                     "\r\n",
                     path ? path : "/ws", key, proto_hdr);
    } else {
        n = snprintf(req, sizeof(req),
                     "GET %s HTTP/1.1\r\n"
                     "Host: localhost\r\n"
                     "Upgrade: websocket\r\n"
                     "Connection: Upgrade\r\n"
                     "Sec-WebSocket-Key: %s\r\n"
                     "Sec-WebSocket-Version: 13\r\n"
                     "\r\n",
                     path ? path : "/ws", key);
    }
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

static bool ws_send_frame(TestWsClient *c, uint8_t opcode, const void *data, size_t len) {
    uint8_t buf[65560];
    c->mask_seq = c->mask_seq * 1664525u + 1013904223u;
    uint32_t mkey = c->mask_seq ? c->mask_seq : 0xCAFEBABEu;
    size_t flen = sh_ws_frame_encode_masked(
        buf, sizeof(buf), opcode, true, false, mkey, (const uint8_t *)data, len);
    if (flen == 0u) return false;
    return write_all(c->fd, buf, flen);
}

static bool ws_send_text(TestWsClient *c, const char *json) {
    return ws_send_frame(c, SH_WS_OP_TEXT, json, strlen(json));
}

static bool ws_recv_frame(
    TestWsClient *c, uint8_t *out_opcode, char *out_buf, size_t out_cap, size_t *out_len)
{
    for (;;) {
        ShWsFrame f;
        ShWsStatus st = sh_ws_parse_frame(c->rx, c->rx_len, 65536u, &f);
        if (st == SH_WS_OK) {
            if (out_opcode) *out_opcode = f.opcode;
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
        if (op == SH_WS_OP_TEXT && skip_type && strstr(out, skip_type) != NULL) {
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
    ASSERT_STR_CONTAINS(resp, "application/javascript", "GET /app.js JS MIME");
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
    /* 2. hello on c1, c2, c3 */
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"hello\",\"playerId\":\"alice\",\"name\":\"Alice\",\"rid\":1}"),
                "c1 send hello");
    ASSERT_TRUE(ws_recv_text_expect(&c1, "presence.state", msg, sizeof(msg)), "c1 recv hello.ok");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"hello.ok\"", "c1 hello.ok type");
    ASSERT_STR_CONTAINS(msg, "\"playerId\":\"alice\"", "c1 hello.ok playerId");
    ASSERT_STR_CONTAINS(msg, "\"rid\":1", "c1 hello.ok rid echo");

    ASSERT_TRUE(ws_send_text(&c2, "{\"t\":\"hello\",\"playerId\":\"bob\",\"name\":\"Bob\"}"), "c2 send hello");
    ASSERT_TRUE(ws_recv_text_expect(&c2, "presence.state", msg, sizeof(msg)), "c2 recv hello.ok");
    ASSERT_STR_CONTAINS(msg, "\"playerId\":\"bob\"", "c2 hello.ok playerId");

    ASSERT_TRUE(ws_send_text(&c3, "{\"t\":\"hello\",\"playerId\":\"carol\",\"name\":\"Carol\"}"), "c3 send hello");
    ASSERT_TRUE(ws_recv_text_expect(&c3, "presence.state", msg, sizeof(msg)), "c3 recv hello.ok");
    ASSERT_STR_CONTAINS(msg, "\"playerId\":\"carol\"", "c3 hello.ok playerId");

    /* 3. JSON ping -> pong */
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"ping\",\"ts\":4242,\"rid\":7}"), "c1 send ping");
    ASSERT_TRUE(ws_recv_text_expect(&c1, "presence.state", msg, sizeof(msg)), "c1 recv pong");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"pong\"", "c1 pong type");
    ASSERT_STR_CONTAINS(msg, "\"ts\":4242", "c1 pong ts echo");
    ASSERT_STR_CONTAINS(msg, "\"rid\":7", "c1 pong rid echo");

    /* 4. RFC 6455 PING -> auto PONG */
    ASSERT_TRUE(ws_send_frame(&c1, SH_WS_OP_PING, "hb1234", 6u), "c1 send WS PING");
    uint8_t rop = 0;
    size_t rlen = 0;
    ASSERT_TRUE(ws_recv_frame(&c1, &rop, msg, sizeof(msg), &rlen), "c1 recv WS PONG");
    ASSERT_EQ_INT(rop, SH_WS_OP_PONG, "WS PING answered with WS PONG");
    ASSERT_TRUE(rlen == 6u && memcmp(msg, "hb1234", 6u) == 0, "WS PONG echoed exact payload");

    /* 5. Binary frame rejected with ERR.BAD_MSG (socket stays open!) */
    uint8_t bin_payload[4] = { 0xDE, 0xAD, 0xBE, 0xEF };
    ASSERT_TRUE(ws_send_frame(&c1, SH_WS_OP_BIN, bin_payload, 4u), "c1 send binary frame");
    ASSERT_TRUE(ws_recv_text_expect(&c1, "presence.state", msg, sizeof(msg)), "c1 recv binary error");
    ASSERT_STR_CONTAINS(msg, "\"code\":\"ERR.BAD_MSG\"", "binary frame rejected with ERR.BAD_MSG");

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
    ASSERT_STR_CONTAINS(msg, "\"t\":\"room.list\"", "room.list type");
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

    /* 10b. Verify sp.lanes1.* subprotocol negotiation & lane framing */
    {
        TestWsClient lc;
        char lhdr[512];
        ASSERT_TRUE(ws_connect(&lc, port, "/ws", NULL, "sp.lanes1.sid42.0.0, sp.plain", lhdr, sizeof(lhdr)),
                    "lanes WS handshake 101");
        ASSERT_STR_CONTAINS(lhdr, "Sec-WebSocket-Protocol: sp.lanes1.sid42.0.0",
                            "negotiated sp.lanes1.* over sp.plain");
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
    ASSERT_TRUE(ws_send_text(&c2, "{\"t\":\"room.leave\"}"), "c2 room.leave");
    ASSERT_TRUE(ws_recv_text_expect(&c2, "presence.state", msg, sizeof(msg)), "c2 recv room.left");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"room.left\"", "c2 got room.left");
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
        ASSERT_TRUE(ws_recv_text_expect(&q[i], "presence.state", msg, sizeof(msg)), "q[i] hello.ok");
        ASSERT_STR_CONTAINS(msg, "\"t\":\"hello.ok\"", "q[i] got hello.ok");
    }

    for (int i = 0; i < 4; i++) {
        ASSERT_TRUE(ws_send_text(&q[i],
            "{\"t\":\"queue.join\",\"difficulties\":[\"normal\"],\"capacities\":[4],\"rules\":[\"standard\"]}"),
            "q[i] queue.join");
        ASSERT_TRUE(ws_recv_text_expect(&q[i], "presence.state", msg, sizeof(msg)), "q[i] queue.joined");
        ASSERT_STR_CONTAINS(msg, "\"t\":\"queue.joined\"", "q[i] got queue.joined");
    }

    /* All 4 should now receive queue.offer */
    uint32_t offer_id = 0;
    for (int i = 0; i < 4; i++) {
        ASSERT_TRUE(ws_recv_text_expect(&q[i], "presence.state", msg, sizeof(msg)), "q[i] queue.offer");
        ASSERT_STR_CONTAINS(msg, "\"t\":\"queue.offer\"", "q[i] got queue.offer");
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
        ASSERT_TRUE(ws_recv_text_expect(&q[i], "presence.state", msg, sizeof(msg)), "q[i] queue.accepted");
        ASSERT_STR_CONTAINS(msg, "\"t\":\"queue.accepted\"", "q[i] got queue.accepted");
    }

    char mm_code[8] = "";
    for (int i = 0; i < 4; i++) {
        ASSERT_TRUE(ws_recv_text_expect(&q[i], "presence.state", msg, sizeof(msg)), "q[i] matchmade room.state");
        ASSERT_STR_CONTAINS(msg, "\"t\":\"room.state\"", "q[i] got matchmade room.state");
        ASSERT_STR_CONTAINS(msg, "\"source\":\"matchmaking\"", "room source is matchmaking");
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
    ASSERT_TRUE(ws_recv_text_expect(&qc, "presence.state", msg, sizeof(msg)), "qc queue.joined");
    ASSERT_TRUE(ws_send_text(&qc, "{\"t\":\"queue.cancel\"}"), "qc queue.cancel");
    ASSERT_TRUE(ws_recv_text_expect(&qc, "presence.state", msg, sizeof(msg)), "qc queue.cancelled");
    ASSERT_STR_CONTAINS(msg, "\"t\":\"queue.cancelled\"", "qc got queue.cancelled");
    ws_close(&qc);

    /* 17. Verify rate limiter enforces burst=40 -> 41st gets ERR.RATE */
    TestWsClient rlc;
    ASSERT_TRUE(ws_connect(&rlc, port, "/ws", NULL, "sp.plain", NULL, 0), "rlc connected");
    int rate_err_count = 0;
    for (int i = 0; i < 50; i++) {
        (void)ws_send_text(&rlc, "{\"t\":\"ping\"}");
        if (ws_recv_text_expect(&rlc, "presence.state", msg, sizeof(msg))) {
            if (strstr(msg, "ERR.RATE") != NULL) rate_err_count++;
        }
    }
    ASSERT_TRUE(rate_err_count > 0, "rate limiter denied burst > 40 with ERR.RATE");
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

    char msg[2048];
    int connected = 0;
    for (int i = 0; i < N_CLIENTS; i++) {
        if (ws_connect(&clients[i], port, "/ws", NULL, "sp.plain", NULL, 0)) {
            char h[96];
            snprintf(h, sizeof(h), "{\"t\":\"hello\",\"playerId\":\"load%d\"}", i);
            if (ws_send_text(&clients[i], h) &&
                ws_recv_text_expect(&clients[i], "presence.state", msg, sizeof(msg)) &&
                strstr(msg, "\"t\":\"hello.ok\"") != NULL) {
                connected++;
            }
        }
    }
    ASSERT_EQ_INT(connected, N_CLIENTS, "all 64 loopback WS clients connected & hello.ok");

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
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"hello.ok\"", "\"rid\":100", msg, sizeof(msg), 16),
                "recv hello.ok");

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

    /* 4. Draft: g.pickBand -> live 30 Hz ticks -> SP_DRAFT -> g.pickSp -> PREP */
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"g.pickBand\",\"band\":0,\"rid\":102}"), "send g.pickBand");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":102", msg, sizeof(msg), 32),
                "recv g.pickBand ok");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"m.public\"", "\"phase\":\"SP_DRAFT\"", msg, sizeof(msg), 64),
                "30 Hz tick advanced match to SP_DRAFT");

    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"g.pickSp\",\"sp\":0,\"rid\":103}"), "send g.pickSp");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":103", msg, sizeof(msg), 32),
                "recv g.pickSp ok");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"m.public\"", "\"phase\":\"PREP\"", msg, sizeof(msg), 64),
                "30 Hz tick advanced match to PREP");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"m.private\"", "\"shop\":[", msg, sizeof(msg), 32),
                "recv PREP m.private with shop");

    /* 5. Prep commands: g.lock -> g.buy -> g.place -> g.speed -> g.ready */
    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"g.lock\",\"slot\":1,\"locked\":true,\"rid\":104}"),
                "send g.lock");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":104", msg, sizeof(msg), 32),
                "recv g.lock ok");

    ASSERT_TRUE(ws_send_text(&c1, "{\"t\":\"g.buy\",\"slot\":0,\"rid\":105}"), "send g.buy slot 0");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"ok\"", "\"rid\":105", msg, sizeof(msg), 32),
                "recv g.buy ok");
    ASSERT_TRUE(ws_recv_matching(&c1, "\"t\":\"m.private\"", "\"hand\":[{\"uid\":", msg, sizeof(msg), 32),
                "recv m.private with purchased unit in hand");

    uint32_t unit_uid = 0;
    const char *hand_p = strstr(msg, "\"hand\":[");
    ASSERT_TRUE(hand_p != NULL && extract_json_u32_field(hand_p, "uid", &unit_uid) && unit_uid > 0u,
                "extracted purchased unit uid from m.private");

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

int main(void) {
    signal(SIGPIPE, SIG_IGN);

    printf("Running sh_server pure-C23 epoll WebSocket + HTTP + Lobby + LiveMatch E2E tests...\n");
    test_sha1_and_rfc6455_vector();
    test_http_and_static_server();
    test_ws_lobby_and_matchmaker_e2e();
    test_64_client_1000_msg_throughput_and_fd_leaks();
    run_live_zero_node_match_e2e(NULL, "synthetic");

    const char *sp_data_dir = getenv("SP_DATA_DIR");
    if (sp_data_dir && sp_data_dir[0] != '\0') {
        run_live_zero_node_match_e2e(sp_data_dir, "data-dir");
    }

    printf("Summary: %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
