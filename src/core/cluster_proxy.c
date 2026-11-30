#define _GNU_SOURCE

#include "stronghold/sh_cluster_proxy.h"
#include "stronghold/sh_server.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#  define MSG_NOSIGNAL 0
#endif

#define CPROXY_INIT_RX_CAP     8192u
#define CPROXY_MAX_HTTP_HDR   32768u
#define CPROXY_MAX_HTTP_BODY  (2u * 1024u * 1024u)
#define CPROXY_STACK_TX_CAP   4096u

/* =========================================================================
 * Internal Utilities: Time, Secure Zero, Key Derivation
 * ========================================================================= */

static void cproxy_zero_mem(void *p, size_t n) {
    volatile uint8_t *vp = (volatile uint8_t *)p;
    for (size_t i = 0; i < n; i++) {
        vp[i] = 0u;
    }
}

static int64_t cproxy_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000L);
}

static int64_t cproxy_mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000L);
}

static int cproxy_norm_timeout(int timeout_ms) {
    return (timeout_ms > 0) ? timeout_ms : SH_CPROXY_DEFAULT_TIMEOUT_MS;
}

static int cproxy_remaining_ms(int64_t deadline_ms) {
    int64_t rem = deadline_ms - cproxy_mono_ms();
    if (rem <= 0) return 0;
    if (rem > 600000) return 600000;
    return (int)rem;
}

SH_API bool sh_cluster_derive_key(
    const char *secret,
    uint8_t out_key[SH_SHA256_BLOCK_SIZE],
    size_t *out_len)
{
    if (!secret || secret[0] == '\0' || !out_key || !out_len) return false;
    size_t slen = strlen(secret);
    memset(out_key, 0, SH_SHA256_BLOCK_SIZE);
    if (slen < SH_SHA256_DIGEST_SIZE || slen > SH_SHA256_BLOCK_SIZE) {
        sh_sha256((const uint8_t *)secret, slen, out_key);
        *out_len = SH_SHA256_DIGEST_SIZE;
    } else {
        memcpy(out_key, secret, slen);
        *out_len = slen;
    }
    return true;
}

/* =========================================================================
 * Internal Utilities: Non-Blocking TCP Connect & Poll-Bounded I/O
 * ========================================================================= */

static int cproxy_set_nonblock(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static ShClusterProxyStatus cproxy_tcp_connect(
    const char *host, uint16_t port, int64_t deadline_ms, int *out_fd)
{
    if (!host || host[0] == '\0' || port == 0u || !out_fd) return SH_CPROXY_ERR_ARGS;
    *out_fd = -1;

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo *res = NULL;
    if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res) {
        return SH_CPROXY_ERR_CONNECT;
    }

    ShClusterProxyStatus last_err = SH_CPROXY_ERR_CONNECT;
    for (struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next) {
        int rem = cproxy_remaining_ms(deadline_ms);
        if (rem <= 0) {
            last_err = SH_CPROXY_ERR_TIMEOUT;
            break;
        }

        int sock_type = ai->ai_socktype;
#ifdef SOCK_NONBLOCK
        sock_type |= SOCK_NONBLOCK;
#endif
#ifdef SOCK_CLOEXEC
        sock_type |= SOCK_CLOEXEC;
#endif
        int fd = socket(ai->ai_family, sock_type, ai->ai_protocol);
        if (fd < 0) continue;
#ifndef SOCK_NONBLOCK
        if (cproxy_set_nonblock(fd) != 0) {
            close(fd);
            continue;
        }
#else
        (void)cproxy_set_nonblock;
#endif
        int one = 1;
        (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

        int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc == 0) {
            *out_fd = fd;
            freeaddrinfo(res);
            return SH_CPROXY_OK;
        }
        if (errno != EINPROGRESS) {
            close(fd);
            last_err = SH_CPROXY_ERR_CONNECT;
            continue;
        }

        while (true) {
            rem = cproxy_remaining_ms(deadline_ms);
            if (rem <= 0) {
                close(fd);
                freeaddrinfo(res);
                return SH_CPROXY_ERR_TIMEOUT;
            }
            struct pollfd pfd;
            pfd.fd = fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            int prc = poll(&pfd, 1, rem);
            if (prc < 0) {
                if (errno == EINTR) continue;
                close(fd);
                last_err = SH_CPROXY_ERR_CONNECT;
                break;
            }
            if (prc == 0) {
                close(fd);
                freeaddrinfo(res);
                return SH_CPROXY_ERR_TIMEOUT;
            }
            int so_err = 0;
            socklen_t slen = sizeof(so_err);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 && so_err == 0) {
                *out_fd = fd;
                freeaddrinfo(res);
                return SH_CPROXY_OK;
            }
            close(fd);
            last_err = SH_CPROXY_ERR_CONNECT;
            break;
        }
    }

    freeaddrinfo(res);
    return last_err;
}

static ShClusterProxyStatus cproxy_write_all(
    int fd, const uint8_t *buf, size_t len, int64_t deadline_ms)
{
    size_t sent = 0u;
    while (sent < len) {
        ssize_t n = send(fd, buf + sent, len - sent, MSG_NOSIGNAL);
        if (n > 0) {
            sent += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            int rem = cproxy_remaining_ms(deadline_ms);
            if (rem <= 0) return SH_CPROXY_ERR_TIMEOUT;
            struct pollfd pfd;
            pfd.fd = fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            int prc = poll(&pfd, 1, rem);
            if (prc < 0) {
                if (errno == EINTR) continue;
                return SH_CPROXY_ERR_IO;
            }
            if (prc == 0) return SH_CPROXY_ERR_TIMEOUT;
            if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) return SH_CPROXY_ERR_IO;
            continue;
        }
        return SH_CPROXY_ERR_IO;
    }
    return SH_CPROXY_OK;
}

static ShClusterProxyStatus cproxy_read_some(
    int fd, uint8_t *buf, size_t cap, int64_t deadline_ms, ssize_t *out_n)
{
    *out_n = 0;
    while (true) {
        ssize_t n = recv(fd, buf, cap, 0);
        if (n >= 0) {
            *out_n = n;
            return SH_CPROXY_OK;
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            int rem = cproxy_remaining_ms(deadline_ms);
            if (rem <= 0) return SH_CPROXY_ERR_TIMEOUT;
            struct pollfd pfd;
            pfd.fd = fd;
            pfd.events = POLLIN;
            pfd.revents = 0;
            int prc = poll(&pfd, 1, rem);
            if (prc < 0) {
                if (errno == EINTR) continue;
                return SH_CPROXY_ERR_IO;
            }
            if (prc == 0) return SH_CPROXY_ERR_TIMEOUT;
            continue;
        }
        return SH_CPROXY_ERR_IO;
    }
}

/* =========================================================================
 * Internal Utilities: Growable Byte Buffer & Minimal JSON Helpers
 * ========================================================================= */

typedef struct CProxyBuf {
    uint8_t *data;
    size_t   cap;
    size_t   len;
    size_t   pos;
} CProxyBuf;

static bool cbuf_reserve(CProxyBuf *b, size_t extra, size_t max_cap) {
    if (b->len >= b->pos && b->pos > 0u) {
        size_t avail = b->len - b->pos;
        if (b->cap - b->len < extra && b->cap - avail >= extra) {
            if (avail > 0u) memmove(b->data, b->data + b->pos, avail);
            b->len = avail;
            b->pos = 0u;
            return true;
        }
    }
    if (b->cap - b->len >= extra) return true;
    if (b->pos > 0u) {
        size_t avail = b->len - b->pos;
        if (avail > 0u) memmove(b->data, b->data + b->pos, avail);
        b->len = avail;
        b->pos = 0u;
    }
    size_t need = b->len + extra;
    if (need > max_cap) return false;
    size_t new_cap = (b->cap > 0u) ? b->cap : CPROXY_INIT_RX_CAP;
    while (new_cap < need) {
        if (new_cap > max_cap / 2u) {
            new_cap = max_cap;
            break;
        }
        new_cap *= 2u;
    }
    uint8_t *nb = (uint8_t *)realloc(b->data, new_cap);
    if (!nb) return false;
    b->data = nb;
    b->cap = new_cap;
    return true;
}

static bool cbuf_append(CProxyBuf *b, const uint8_t *src, size_t n, size_t max_cap) {
    if (n == 0u) return true;
    if (!cbuf_reserve(b, n, max_cap)) return false;
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return true;
}

/* Find header delimiter "\r\n\r\n" in buf[pos..len). Returns offset of end of headers
 * relative to buf->data, or 0 if not yet found. */
static size_t cproxy_find_hdr_end(const uint8_t *buf, size_t start, size_t len) {
    if (len < start + 4u) return 0u;
    for (size_t i = start; i + 3u < len; i++) {
        if (buf[i] == '\r' && buf[i + 1u] == '\n' &&
            buf[i + 2u] == '\r' && buf[i + 3u] == '\n') {
            return i + 4u;
        }
    }
    return 0u;
}

/* Parse HTTP/1.x status code from first line. Returns true on success. */
static bool cproxy_parse_http_status(const char *hdr, size_t hdr_len, int *out_status) {
    if (hdr_len < 12u || memcmp(hdr, "HTTP/1.", 7u) != 0) return false;
    size_t i = 7u;
    while (i < hdr_len && hdr[i] != ' ' && hdr[i] != '\r' && hdr[i] != '\n') i++;
    while (i < hdr_len && hdr[i] == ' ') i++;
    if (i + 3u > hdr_len) return false;
    if (!isdigit((unsigned char)hdr[i]) ||
        !isdigit((unsigned char)hdr[i + 1u]) ||
        !isdigit((unsigned char)hdr[i + 2u])) {
        return false;
    }
    *out_status = (hdr[i] - '0') * 100 + (hdr[i + 1u] - '0') * 10 + (hdr[i + 2u] - '0');
    return true;
}

/* Case-insensitive HTTP header lookup. Copies trimmed value into out. */
static bool cproxy_http_get_header(
    const char *hdr, size_t hdr_len,
    const char *name,
    char *out, size_t out_cap)
{
    size_t nlen = strlen(name);
    size_t pos = 0u;
    /* Skip status line */
    while (pos + 1u < hdr_len && !(hdr[pos] == '\r' && hdr[pos + 1u] == '\n')) pos++;
    if (pos + 2u >= hdr_len) return false;
    pos += 2u;

    while (pos < hdr_len) {
        size_t line_end = pos;
        while (line_end + 1u < hdr_len && !(hdr[line_end] == '\r' && hdr[line_end + 1u] == '\n')) {
            line_end++;
        }
        if (line_end == pos) break;
        const char *line = hdr + pos;
        size_t llen = line_end - pos;
        if (llen > nlen && line[nlen] == ':' && strncasecmp(line, name, nlen) == 0) {
            const char *v = line + nlen + 1u;
            size_t vlen = llen - nlen - 1u;
            while (vlen > 0u && (*v == ' ' || *v == '\t')) { v++; vlen--; }
            while (vlen > 0u && (v[vlen - 1u] == ' ' || v[vlen - 1u] == '\t')) vlen--;
            if (out && out_cap > 0u) {
                size_t cp = (vlen < out_cap - 1u) ? vlen : (out_cap - 1u);
                memcpy(out, v, cp);
                out[cp] = '\0';
            }
            return true;
        }
        pos = line_end + 2u;
    }
    return false;
}

static bool cproxy_contains_ci(const char *hay, const char *needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0u) return true;
    for (const char *p = hay; *p; p++) {
        if (strncasecmp(p, needle, nlen) == 0) return true;
    }
    return false;
}

/* Minimal JSON field extractors (safe against embedded strings / whitespace). */
static const char *cproxy_json_find_value(const char *json, size_t len, const char *key) {
    size_t klen = strlen(key);
    if (!json || len < klen + 4u) return NULL;
    size_t i = 0u;
    while (i < len) {
        if (json[i] != '"') {
            i++;
            continue;
        }
        size_t start = i + 1u;
        size_t j = start;
        while (j < len && json[j] != '"') {
            if (json[j] == '\\' && j + 1u < len) j += 2u;
            else j++;
        }
        if (j >= len) break;
        size_t slen = j - start;
        size_t after = j + 1u;
        while (after < len && (json[after] == ' ' || json[after] == '\t' ||
                               json[after] == '\r' || json[after] == '\n')) {
            after++;
        }
        if (after < len && json[after] == ':') {
            if (slen == klen && memcmp(json + start, key, klen) == 0) {
                after++;
                while (after < len && (json[after] == ' ' || json[after] == '\t' ||
                                       json[after] == '\r' || json[after] == '\n')) {
                    after++;
                }
                return (after < len) ? (json + after) : NULL;
            }
        }
        i = j + 1u;
    }
    return NULL;
}

static bool cproxy_json_get_string(
    const char *json, size_t len, const char *key, char *out, size_t out_cap)
{
    if (!out || out_cap == 0u) return false;
    out[0] = '\0';
    const char *v = cproxy_json_find_value(json, len, key);
    if (!v || *v != '"') return false;
    const char *end = json + len;
    v++;
    size_t w = 0u;
    while (v < end && *v != '"') {
        char ch = *v++;
        if (ch == '\\') {
            if (v >= end) return false;
            char esc = *v++;
            switch (esc) {
                case '"':  ch = '"';  break;
                case '\\': ch = '\\'; break;
                case '/':  ch = '/';  break;
                case 'n':  ch = '\n'; break;
                case 'r':  ch = '\r'; break;
                case 't':  ch = '\t'; break;
                default:   ch = esc;  break;
            }
        }
        if (w + 1u < out_cap) out[w++] = ch;
    }
    if (v >= end || *v != '"') return false;
    out[w] = '\0';
    return true;
}

static bool cproxy_json_get_i64(
    const char *json, size_t len, const char *key, int64_t *out_val)
{
    const char *v = cproxy_json_find_value(json, len, key);
    if (!v) return false;
    const char *end = json + len;
    bool neg = false;
    if (v < end && *v == '-') {
        neg = true;
        v++;
    }
    if (v >= end || !isdigit((unsigned char)*v)) return false;
    uint64_t acc = 0u;
    while (v < end && isdigit((unsigned char)*v)) {
        uint64_t d = (uint64_t)(*v - '0');
        if (acc > (UINT64_MAX - d) / 10u) return false;
        acc = acc * 10u + d;
        v++;
    }
    if (neg) {
        if (acc > (uint64_t)INT64_MAX + 1u) return false;
        *out_val = (acc == (uint64_t)INT64_MAX + 1u) ? INT64_MIN : -(int64_t)acc;
    } else {
        if (acc > (uint64_t)INT64_MAX) return false;
        *out_val = (int64_t)acc;
    }
    return true;
}

static bool cproxy_json_get_bool(
    const char *json, size_t len, const char *key, bool *out_val)
{
    const char *v = cproxy_json_find_value(json, len, key);
    if (!v) return false;
    size_t rem = (size_t)((json + len) - v);
    if (rem >= 4u && memcmp(v, "true", 4u) == 0) {
        *out_val = true;
        return true;
    }
    if (rem >= 5u && memcmp(v, "false", 5u) == 0) {
        *out_val = false;
        return true;
    }
    return false;
}

/* Appends a JSON-escaped string (without surrounding quotes) into dst. */
static bool cproxy_json_escape_append(
    char *dst, size_t dst_cap, size_t *io_pos, const char *s)
{
    if (!s) return true;
    size_t p = *io_pos;
    for (const unsigned char *u = (const unsigned char *)s; *u; u++) {
        unsigned char c = *u;
        if (c == '"' || c == '\\') {
            if (p + 2u >= dst_cap) return false;
            dst[p++] = '\\';
            dst[p++] = (char)c;
        } else if (c == '\n') {
            if (p + 2u >= dst_cap) return false;
            dst[p++] = '\\';
            dst[p++] = 'n';
        } else if (c == '\r') {
            if (p + 2u >= dst_cap) return false;
            dst[p++] = '\\';
            dst[p++] = 'r';
        } else if (c == '\t') {
            if (p + 2u >= dst_cap) return false;
            dst[p++] = '\\';
            dst[p++] = 't';
        } else if (c < 0x20u) {
            if (p + 6u >= dst_cap) return false;
            int n = snprintf(dst + p, dst_cap - p, "\\u%04x", (unsigned)c);
            if (n != 6) return false;
            p += 6u;
        } else {
            if (p + 1u >= dst_cap) return false;
            dst[p++] = (char)c;
        }
    }
    dst[p] = '\0';
    *io_pos = p;
    return true;
}

/* =========================================================================
 * 1. Signed Cluster HTTP RPC Client (POST /_cluster/rpc & /prepare)
 * ========================================================================= */

static ShClusterProxyStatus cproxy_read_chunked_body(
    int fd, CProxyBuf *rx, int64_t deadline_ms, CProxyBuf *out_body)
{
    while (true) {
        /* Locate chunk-size line ending in \r\n */
        size_t crlf = 0u;
        bool found = false;
        while (!found) {
            for (size_t i = rx->pos; i + 1u < rx->len; i++) {
                if (rx->data[i] == '\r' && rx->data[i + 1u] == '\n') {
                    crlf = i;
                    found = true;
                    break;
                }
            }
            if (found) break;
            if (!cbuf_reserve(rx, 4096u, CPROXY_MAX_HTTP_BODY + CPROXY_MAX_HTTP_HDR)) {
                return SH_CPROXY_ERR_PROTO;
            }
            ssize_t n = 0;
            ShClusterProxyStatus st = cproxy_read_some(
                fd, rx->data + rx->len, rx->cap - rx->len, deadline_ms, &n);
            if (st != SH_CPROXY_OK) return st;
            if (n == 0) return SH_CPROXY_ERR_PROTO;
            rx->len += (size_t)n;
        }

        /* Parse hex chunk size (stopping at ';' chunk-ext or whitespace) */
        size_t chunk_len = 0u;
        size_t i = rx->pos;
        while (i < crlf && (rx->data[i] == ' ' || rx->data[i] == '\t')) i++;
        bool any_hex = false;
        while (i < crlf) {
            uint8_t c = rx->data[i];
            unsigned v = 0u;
            if (c >= '0' && c <= '9') v = (unsigned)(c - '0');
            else if (c >= 'a' && c <= 'f') v = 10u + (unsigned)(c - 'a');
            else if (c >= 'A' && c <= 'F') v = 10u + (unsigned)(c - 'A');
            else if (c == ';' || c == ' ' || c == '\t') break;
            else return SH_CPROXY_ERR_PROTO;
            any_hex = true;
            if (chunk_len > (CPROXY_MAX_HTTP_BODY - v) / 16u) return SH_CPROXY_ERR_PROTO;
            chunk_len = chunk_len * 16u + v;
            i++;
        }
        if (!any_hex) return SH_CPROXY_ERR_PROTO;

        rx->pos = crlf + 2u;

        if (chunk_len == 0u) {
            /* Consume optional trailer headers up to terminating \r\n */
            return SH_CPROXY_OK;
        }

        if (out_body->len + chunk_len > CPROXY_MAX_HTTP_BODY) {
            return SH_CPROXY_ERR_PROTO;
        }

        /* Ensure chunk_len + 2 (\r\n) bytes are available */
        size_t need = chunk_len + 2u;
        while (rx->len - rx->pos < need) {
            size_t missing = need - (rx->len - rx->pos);
            if (!cbuf_reserve(rx, missing < 4096u ? 4096u : missing,
                              CPROXY_MAX_HTTP_BODY + CPROXY_MAX_HTTP_HDR)) {
                return SH_CPROXY_ERR_OOM;
            }
            ssize_t n = 0;
            ShClusterProxyStatus st = cproxy_read_some(
                fd, rx->data + rx->len, rx->cap - rx->len, deadline_ms, &n);
            if (st != SH_CPROXY_OK) return st;
            if (n == 0) return SH_CPROXY_ERR_PROTO;
            rx->len += (size_t)n;
        }

        if (rx->data[rx->pos + chunk_len] != '\r' || rx->data[rx->pos + chunk_len + 1u] != '\n') {
            return SH_CPROXY_ERR_PROTO;
        }
        if (!cbuf_append(out_body, rx->data + rx->pos, chunk_len, CPROXY_MAX_HTTP_BODY)) {
            return SH_CPROXY_ERR_OOM;
        }
        rx->pos += need;
    }
}

SH_API ShClusterProxyStatus sh_cluster_rpc_call(
    const char *host,
    uint16_t port,
    const char *path,
    const ShRpcAuth *auth,
    const char *req_body,
    size_t req_body_len,
    int timeout_ms,
    char *resp_body_buf,
    size_t resp_body_cap,
    ShClusterRpcResponse *out_resp)
{
    if (resp_body_buf && resp_body_cap > 0u) resp_body_buf[0] = '\0';
    if (out_resp) memset(out_resp, 0, sizeof(*out_resp));

    if (!host || host[0] == '\0' || port == 0u || !auth) return SH_CPROXY_ERR_ARGS;
    if (req_body_len > 0u && !req_body) return SH_CPROXY_ERR_ARGS;

    const char *rpc_path = (path && path[0] != '\0') ? path : SH_RPC_PATH;
    ShRpcHeaders hdrs;
    if (!sh_rpc_sign(auth, rpc_path, (const uint8_t *)req_body, req_body_len,
                     cproxy_now_ms(), NULL, &hdrs)) {
        return SH_CPROXY_ERR_AUTH;
    }

    int64_t deadline_ms = cproxy_mono_ms() + (int64_t)cproxy_norm_timeout(timeout_ms);
    int fd = -1;
    ShClusterProxyStatus st = cproxy_tcp_connect(host, port, deadline_ms, &fd);
    if (st != SH_CPROXY_OK) return st;

    char req_hdr[1024];
    int hlen = snprintf(
        req_hdr, sizeof(req_hdr),
        "POST %s HTTP/1.1\r\n"
        "Host: %s:%u\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: %zu\r\n"
        "X-Ark-Cluster-Rpc-Scope: %s\r\n"
        "X-Ark-Cluster-Rpc-Ts: %s\r\n"
        "X-Ark-Cluster-Rpc-Nonce: %s\r\n"
        "X-Ark-Cluster-Rpc-Sig: %s\r\n"
        "Connection: close\r\n\r\n",
        rpc_path, host, (unsigned)port, req_body_len,
        hdrs.scope, hdrs.time_str, hdrs.nonce, hdrs.signature);
    if (hlen <= 0 || (size_t)hlen >= sizeof(req_hdr)) {
        close(fd);
        return SH_CPROXY_ERR_ARGS;
    }

    st = cproxy_write_all(fd, (const uint8_t *)req_hdr, (size_t)hlen, deadline_ms);
    if (st == SH_CPROXY_OK && req_body_len > 0u) {
        st = cproxy_write_all(fd, (const uint8_t *)req_body, req_body_len, deadline_ms);
    }
    if (st != SH_CPROXY_OK) {
        close(fd);
        return st;
    }

    CProxyBuf rx;
    memset(&rx, 0, sizeof(rx));
    CProxyBuf decoded_body;
    memset(&decoded_body, 0, sizeof(decoded_body));

    /* Read HTTP response headers */
    size_t hdr_end = 0u;
    while (hdr_end == 0u) {
        if (!cbuf_reserve(&rx, 4096u, CPROXY_MAX_HTTP_HDR + CPROXY_MAX_HTTP_BODY)) {
            st = SH_CPROXY_ERR_OOM;
            goto cleanup;
        }
        ssize_t n = 0;
        st = cproxy_read_some(fd, rx.data + rx.len, rx.cap - rx.len, deadline_ms, &n);
        if (st != SH_CPROXY_OK) goto cleanup;
        if (n == 0) {
            st = SH_CPROXY_ERR_PROTO;
            goto cleanup;
        }
        rx.len += (size_t)n;
        hdr_end = cproxy_find_hdr_end(rx.data, 0u, rx.len);
        if (hdr_end == 0u && rx.len > CPROXY_MAX_HTTP_HDR) {
            st = SH_CPROXY_ERR_PROTO;
            goto cleanup;
        }
    }

    int http_status = 0;
    if (!cproxy_parse_http_status((const char *)rx.data, hdr_end, &http_status)) {
        st = SH_CPROXY_ERR_PROTO;
        goto cleanup;
    }

    char te_val[128] = "";
    char cl_val[64] = "";
    bool is_chunked = cproxy_http_get_header(
        (const char *)rx.data, hdr_end, "Transfer-Encoding", te_val, sizeof(te_val)) &&
        cproxy_contains_ci(te_val, "chunked");
    bool has_cl = cproxy_http_get_header(
        (const char *)rx.data, hdr_end, "Content-Length", cl_val, sizeof(cl_val));

    rx.pos = hdr_end;

    const uint8_t *body_ptr = NULL;
    size_t body_len = 0u;

    if (is_chunked) {
        st = cproxy_read_chunked_body(fd, &rx, deadline_ms, &decoded_body);
        if (st != SH_CPROXY_OK) goto cleanup;
        body_ptr = decoded_body.data;
        body_len = decoded_body.len;
    } else if (has_cl) {
        char *endp = NULL;
        errno = 0;
        unsigned long long cl = strtoull(cl_val, &endp, 10);
        if (errno != 0 || !endp || *endp != '\0' || cl > CPROXY_MAX_HTTP_BODY) {
            st = SH_CPROXY_ERR_PROTO;
            goto cleanup;
        }
        size_t target = (size_t)cl;
        while (rx.len - rx.pos < target) {
            size_t missing = target - (rx.len - rx.pos);
            if (!cbuf_reserve(&rx, missing < 4096u ? 4096u : missing,
                              CPROXY_MAX_HTTP_HDR + CPROXY_MAX_HTTP_BODY)) {
                st = SH_CPROXY_ERR_OOM;
                goto cleanup;
            }
            ssize_t n = 0;
            st = cproxy_read_some(fd, rx.data + rx.len, rx.cap - rx.len, deadline_ms, &n);
            if (st != SH_CPROXY_OK) goto cleanup;
            if (n == 0) {
                st = SH_CPROXY_ERR_PROTO;
                goto cleanup;
            }
            rx.len += (size_t)n;
        }
        body_ptr = rx.data + rx.pos;
        body_len = target;
    } else {
        /* Read until EOF (Connection: close) */
        while (true) {
            if (!cbuf_reserve(&rx, 4096u, CPROXY_MAX_HTTP_HDR + CPROXY_MAX_HTTP_BODY)) {
                break;
            }
            ssize_t n = 0;
            st = cproxy_read_some(fd, rx.data + rx.len, rx.cap - rx.len, deadline_ms, &n);
            if (st != SH_CPROXY_OK) goto cleanup;
            if (n == 0) break;
            rx.len += (size_t)n;
        }
        body_ptr = rx.data + rx.pos;
        body_len = rx.len - rx.pos;
    }

    bool truncated = false;
    size_t copied = 0u;
    if (resp_body_buf && resp_body_cap > 0u) {
        size_t max_copy = resp_body_cap - 1u;
        if (body_len > max_copy) {
            copied = max_copy;
            truncated = true;
        } else {
            copied = body_len;
        }
        if (copied > 0u && body_ptr) {
            memcpy(resp_body_buf, body_ptr, copied);
        }
        resp_body_buf[copied] = '\0';
    } else if (body_len > 0u) {
        truncated = true;
    }

    if (out_resp) {
        out_resp->http_status = http_status;
        out_resp->body_len = copied;
        out_resp->truncated = truncated;
    }
    st = SH_CPROXY_OK;

cleanup:
    free(rx.data);
    free(decoded_body.data);
    close(fd);
    return st;
}

/* =========================================================================
 * Internal Shared WebSocket RFC 6455 Client Engine
 * ========================================================================= */

static ShClusterProxyStatus ws_send_masked_frame(
    int fd, uint8_t opcode, const uint8_t *payload, size_t payload_len, int64_t deadline_ms)
{
    uint8_t mbytes[4];
    if (!sh_random_bytes(mbytes, sizeof(mbytes))) {
        mbytes[0] = 0x5Au; mbytes[1] = 0xA5u; mbytes[2] = 0x3Cu; mbytes[3] = 0xC3u;
    }
    uint32_t mask_key = ((uint32_t)mbytes[0] << 24) |
                        ((uint32_t)mbytes[1] << 16) |
                        ((uint32_t)mbytes[2] << 8)  |
                        (uint32_t)mbytes[3];

    size_t need = SH_WS_MAX_HEADER_LEN + payload_len;
    uint8_t stack_buf[CPROXY_STACK_TX_CAP];
    uint8_t *tx_buf = stack_buf;
    bool heap = false;
    if (need > sizeof(stack_buf)) {
        tx_buf = (uint8_t *)malloc(need);
        if (!tx_buf) return SH_CPROXY_ERR_OOM;
        heap = true;
    }

    size_t flen = sh_ws_frame_encode_masked(
        tx_buf, need, opcode, true, false, mask_key, payload, payload_len);
    if (flen == 0u) {
        if (heap) free(tx_buf);
        return SH_CPROXY_ERR_PROTO;
    }

    ShClusterProxyStatus st = cproxy_write_all(fd, tx_buf, flen, deadline_ms);
    if (heap) free(tx_buf);
    return st;
}

static ShClusterProxyStatus ws_handshake_connect(
    const char *host,
    uint16_t port,
    const char *path,
    const char *subprotocol,
    const char *extra_headers,
    const ShLinkAuth *opt_link_auth,
    const char *opt_sent_nonce,
    int64_t deadline_ms,
    int *out_fd,
    CProxyBuf *out_rx,
    char out_peer_proof[65])
{
    *out_fd = -1;
    memset(out_rx, 0, sizeof(*out_rx));
    if (out_peer_proof) out_peer_proof[0] = '\0';

    uint8_t key_raw[16];
    if (!sh_random_bytes(key_raw, sizeof(key_raw))) return SH_CPROXY_ERR_IO;
    char ws_key[32];
    size_t klen = sh_base64_encode(key_raw, sizeof(key_raw), ws_key, sizeof(ws_key));
    if (klen != 24u) return SH_CPROXY_ERR_PROTO;

    char expected_accept[29];
    if (!sh_ws_compute_accept(ws_key, klen, expected_accept)) return SH_CPROXY_ERR_PROTO;

    int fd = -1;
    ShClusterProxyStatus st = cproxy_tcp_connect(host, port, deadline_ms, &fd);
    if (st != SH_CPROXY_OK) return st;

    char req[1536];
    int n = snprintf(
        req, sizeof(req),
        "GET %s HTTP/1.1\r\n"
        "Host: %s:%u\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: %s\r\n"
        "Sec-WebSocket-Version: 13\r\n"
        "%s%s%s"
        "%s"
        "\r\n",
        path, host, (unsigned)port, ws_key,
        (subprotocol && subprotocol[0]) ? "Sec-WebSocket-Protocol: " : "",
        (subprotocol && subprotocol[0]) ? subprotocol : "",
        (subprotocol && subprotocol[0]) ? "\r\n" : "",
        extra_headers ? extra_headers : "");
    if (n <= 0 || (size_t)n >= sizeof(req)) {
        close(fd);
        return SH_CPROXY_ERR_ARGS;
    }

    st = cproxy_write_all(fd, (const uint8_t *)req, (size_t)n, deadline_ms);
    if (st != SH_CPROXY_OK) {
        close(fd);
        return st;
    }

    size_t hdr_end = 0u;
    while (hdr_end == 0u) {
        if (!cbuf_reserve(out_rx, 4096u, CPROXY_MAX_HTTP_HDR + SH_CPROXY_WS_MAX_FRAME)) {
            free(out_rx->data);
            memset(out_rx, 0, sizeof(*out_rx));
            close(fd);
            return SH_CPROXY_ERR_OOM;
        }
        ssize_t r = 0;
        st = cproxy_read_some(fd, out_rx->data + out_rx->len, out_rx->cap - out_rx->len,
                              deadline_ms, &r);
        if (st != SH_CPROXY_OK || r == 0) {
            free(out_rx->data);
            memset(out_rx, 0, sizeof(*out_rx));
            close(fd);
            return (st != SH_CPROXY_OK) ? st : SH_CPROXY_ERR_CLOSED;
        }
        out_rx->len += (size_t)r;
        hdr_end = cproxy_find_hdr_end(out_rx->data, 0u, out_rx->len);
        if (hdr_end == 0u && out_rx->len > CPROXY_MAX_HTTP_HDR) {
            free(out_rx->data);
            memset(out_rx, 0, sizeof(*out_rx));
            close(fd);
            return SH_CPROXY_ERR_PROTO;
        }
    }

    int status = 0;
    if (!cproxy_parse_http_status((const char *)out_rx->data, hdr_end, &status)) {
        free(out_rx->data);
        memset(out_rx, 0, sizeof(*out_rx));
        close(fd);
        return SH_CPROXY_ERR_PROTO;
    }
    if (status != 101) {
        free(out_rx->data);
        memset(out_rx, 0, sizeof(*out_rx));
        close(fd);
        return (status == 401 || status == 403) ? SH_CPROXY_ERR_AUTH : SH_CPROXY_ERR_HTTP;
    }

    char got_accept[64] = "";
    if (!cproxy_http_get_header((const char *)out_rx->data, hdr_end,
                                "Sec-WebSocket-Accept", got_accept, sizeof(got_accept)) ||
        strlen(got_accept) != 28u ||
        !sh_ct_equal((const uint8_t *)got_accept, (const uint8_t *)expected_accept, 28u)) {
        free(out_rx->data);
        memset(out_rx, 0, sizeof(*out_rx));
        close(fd);
        return SH_CPROXY_ERR_PROTO;
    }

    if (opt_link_auth && opt_sent_nonce) {
        char srv_proof[80] = "";
        if (!cproxy_http_get_header((const char *)out_rx->data, hdr_end,
                                    "X-Ark-Cluster-Link-Proof", srv_proof, sizeof(srv_proof)) ||
            !sh_link_verify_proof(opt_link_auth, opt_sent_nonce, srv_proof)) {
            free(out_rx->data);
            memset(out_rx, 0, sizeof(*out_rx));
            close(fd);
            return SH_CPROXY_ERR_AUTH;
        }
        if (out_peer_proof) {
            memcpy(out_peer_proof, srv_proof, 65u);
        }
    }

    /* Advance rx->pos past HTTP 101 headers, preserving any pipelined WS frames */
    out_rx->pos = hdr_end;
    *out_fd = fd;
    return SH_CPROXY_OK;
}

static ShClusterProxyStatus ws_recv_message(
    int fd,
    CProxyBuf *rx,
    uint8_t *out_opcode,
    uint8_t *out_buf,
    size_t out_cap,
    size_t *out_len,
    int64_t deadline_ms)
{
    bool in_frag = false;
    uint8_t msg_op = 0u;
    size_t msg_len = 0u;

    while (true) {
        ShWsFrame frame;
        memset(&frame, 0, sizeof(frame));
        size_t avail = rx->len - rx->pos;
        ShWsStatus wst = (avail > 0u)
                             ? sh_ws_parse_frame(rx->data + rx->pos, avail,
                                                 SH_CPROXY_WS_MAX_FRAME, &frame)
                             : SH_WS_NEED_MORE;

        if (wst == SH_WS_NEED_MORE) {
            if (!cbuf_reserve(rx, 4096u, SH_CPROXY_WS_MAX_FRAME + 64u)) {
                return SH_CPROXY_ERR_OOM;
            }
            ssize_t r = 0;
            ShClusterProxyStatus st = cproxy_read_some(
                fd, rx->data + rx->len, rx->cap - rx->len, deadline_ms, &r);
            if (st != SH_CPROXY_OK) return st;
            if (r == 0) return SH_CPROXY_ERR_CLOSED;
            rx->len += (size_t)r;
            continue;
        }
        if (wst != SH_WS_OK) {
            return SH_CPROXY_ERR_PROTO;
        }

        uint8_t *mut_payload = rx->data + rx->pos + frame.header_len;
        size_t plen = (size_t)frame.payload_len;
        if (frame.masked && plen > 0u) {
            sh_ws_mask_inplace(mut_payload, plen, frame.mask_key);
        }

        /* Advance consumer offset after copying/processing */
        size_t next_pos = rx->pos + frame.total_len;

        if (frame.opcode == SH_WS_OP_PING) {
            uint8_t ping_copy[125];
            size_t pc = plen <= sizeof(ping_copy) ? plen : sizeof(ping_copy);
            if (pc > 0u) memcpy(ping_copy, mut_payload, pc);
            rx->pos = next_pos;
            (void)ws_send_masked_frame(fd, SH_WS_OP_PONG, ping_copy, pc, deadline_ms);
            continue;
        }
        if (frame.opcode == SH_WS_OP_PONG) {
            rx->pos = next_pos;
            continue;
        }
        if (frame.opcode == SH_WS_OP_CLOSE) {
            rx->pos = next_pos;
            return SH_CPROXY_ERR_CLOSED;
        }

        if (frame.opcode == SH_WS_OP_TEXT || frame.opcode == SH_WS_OP_BIN) {
            if (in_frag) return SH_CPROXY_ERR_PROTO;
            msg_op = frame.opcode;
            msg_len = 0u;
            if (plen > out_cap) {
                rx->pos = next_pos;
                return SH_CPROXY_ERR_BUF_SMALL;
            }
            if (plen > 0u) memcpy(out_buf, mut_payload, plen);
            msg_len = plen;
            rx->pos = next_pos;
            if (frame.fin) {
                *out_opcode = msg_op;
                *out_len = msg_len;
                return SH_CPROXY_OK;
            }
            in_frag = true;
            continue;
        }

        if (frame.opcode == SH_WS_OP_CONT) {
            if (!in_frag) return SH_CPROXY_ERR_PROTO;
            if (msg_len + plen > out_cap) {
                rx->pos = next_pos;
                return SH_CPROXY_ERR_BUF_SMALL;
            }
            if (plen > 0u) memcpy(out_buf + msg_len, mut_payload, plen);
            msg_len += plen;
            rx->pos = next_pos;
            if (frame.fin) {
                *out_opcode = msg_op;
                *out_len = msg_len;
                return SH_CPROXY_OK;
            }
            continue;
        }

        rx->pos = next_pos;
        return SH_CPROXY_ERR_PROTO;
    }
}

static void ws_send_close_best_effort(int fd) {
    if (fd < 0) return;
    uint8_t close_body[2] = { 0x03u, 0xE8u }; /* 1000 normal closure */
    int64_t dl = cproxy_mono_ms() + 200;
    (void)ws_send_masked_frame(fd, SH_WS_OP_CLOSE, close_body, sizeof(close_body), dl);
}

/* =========================================================================
 * 2. Mutually-Authenticated Binary Link Client (GET /_cluster/link)
 * ========================================================================= */

SH_API ShClusterProxyStatus sh_cluster_link_connect(
    ShClusterLink *link,
    const char *host,
    uint16_t port,
    const ShLinkAuth *auth,
    int timeout_ms)
{
    if (!link || !host || host[0] == '\0' || port == 0u || !auth) {
        return SH_CPROXY_ERR_ARGS;
    }
    memset(link, 0, sizeof(*link));
    link->fd = -1;

    ShRpcHeaders lhdrs;
    if (!sh_link_sign(auth, cproxy_now_ms(), NULL, &lhdrs)) {
        return SH_CPROXY_ERR_AUTH;
    }

    char extra[512];
    int en = snprintf(
        extra, sizeof(extra),
        "X-Ark-Cluster-Link-Scope: %s\r\n"
        "X-Ark-Cluster-Link-Ts: %s\r\n"
        "X-Ark-Cluster-Link-Nonce: %s\r\n"
        "X-Ark-Cluster-Link-Sig: %s\r\n",
        lhdrs.scope, lhdrs.time_str, lhdrs.nonce, lhdrs.signature);
    if (en <= 0 || (size_t)en >= sizeof(extra)) return SH_CPROXY_ERR_ARGS;

    int64_t deadline_ms = cproxy_mono_ms() + (int64_t)cproxy_norm_timeout(timeout_ms);
    CProxyBuf rx;
    int fd = -1;
    ShClusterProxyStatus st = ws_handshake_connect(
        host, port, SH_LINK_PATH, NULL, extra, auth, lhdrs.nonce,
        deadline_ms, &fd, &rx, link->peer_proof);
    if (st != SH_CPROXY_OK) return st;

    link->fd = fd;
    link->rx_buf = rx.data;
    link->rx_cap = rx.cap;
    link->rx_len = rx.len;
    link->rx_pos = rx.pos;
    link->connected = true;
    return SH_CPROXY_OK;
}

SH_API ShClusterProxyStatus sh_cluster_link_send(
    ShClusterLink *link,
    const uint8_t *mux_frame,
    size_t mux_len,
    int timeout_ms)
{
    if (!link || !link->connected || link->fd < 0 || !mux_frame || mux_len == 0u) {
        return SH_CPROXY_ERR_ARGS;
    }
    int64_t deadline_ms = cproxy_mono_ms() + (int64_t)cproxy_norm_timeout(timeout_ms);
    return ws_send_masked_frame(link->fd, SH_WS_OP_BIN, mux_frame, mux_len, deadline_ms);
}

SH_API ShClusterProxyStatus sh_cluster_link_send_open(
    ShClusterLink *link,
    uint32_t conn_id,
    const char *ip,
    const char *origin,
    const char *proto,
    const char *id,
    int timeout_ms)
{
    if (!link || !link->connected) return SH_CPROXY_ERR_ARGS;
    uint8_t buf[2048];
    size_t n = sh_link_encode_open(buf, sizeof(buf), conn_id, ip, origin, proto, id);
    if (n == 0u) return SH_CPROXY_ERR_ARGS;
    return sh_cluster_link_send(link, buf, n, timeout_ms);
}

SH_API ShClusterProxyStatus sh_cluster_link_send_data(
    ShClusterLink *link,
    uint32_t conn_id,
    const uint8_t *data,
    size_t data_len,
    int timeout_ms)
{
    if (!link || !link->connected || (data_len > 0u && !data)) return SH_CPROXY_ERR_ARGS;
    size_t need = SH_LINK_HEADER_LEN + data_len;
    uint8_t stack_buf[CPROXY_STACK_TX_CAP];
    uint8_t *buf = stack_buf;
    bool heap = false;
    if (need > sizeof(stack_buf)) {
        buf = (uint8_t *)malloc(need);
        if (!buf) return SH_CPROXY_ERR_OOM;
        heap = true;
    }
    size_t n = sh_link_encode_data(buf, need, conn_id, data, data_len);
    ShClusterProxyStatus st = (n > 0u)
                                  ? sh_cluster_link_send(link, buf, n, timeout_ms)
                                  : SH_CPROXY_ERR_ARGS;
    if (heap) free(buf);
    return st;
}

SH_API ShClusterProxyStatus sh_cluster_link_send_fanout(
    ShClusterLink *link,
    const ShLinkFanoutTarget *targets,
    uint32_t target_count,
    const uint8_t *shared,
    size_t shared_len,
    int timeout_ms)
{
    if (!link || !link->connected || !targets || target_count == 0u) return SH_CPROXY_ERR_ARGS;
    size_t est = 16u + shared_len;
    for (uint32_t i = 0u; i < target_count; i++) {
        est += 12u + (size_t)targets[i].prefix_len + (size_t)targets[i].suffix_len;
    }
    if (est > SH_LINK_MAX_FRAME) return SH_CPROXY_ERR_ARGS;
    uint8_t *buf = (uint8_t *)malloc(est);
    if (!buf) return SH_CPROXY_ERR_OOM;
    size_t n = sh_link_encode_fanout(buf, est, targets, target_count, shared, shared_len);
    ShClusterProxyStatus st = (n > 0u)
                                  ? sh_cluster_link_send(link, buf, n, timeout_ms)
                                  : SH_CPROXY_ERR_ARGS;
    free(buf);
    return st;
}

SH_API ShClusterProxyStatus sh_cluster_link_send_close(
    ShClusterLink *link,
    uint32_t conn_id,
    uint16_t code,
    const uint8_t *reason,
    size_t reason_len,
    int timeout_ms)
{
    if (!link || !link->connected) return SH_CPROXY_ERR_ARGS;
    uint8_t buf[256];
    size_t n = sh_link_encode_close(buf, sizeof(buf), conn_id, code, reason, reason_len);
    if (n == 0u) return SH_CPROXY_ERR_ARGS;
    return sh_cluster_link_send(link, buf, n, timeout_ms);
}

SH_API ShClusterProxyStatus sh_cluster_link_recv(
    ShClusterLink *link,
    uint8_t *out_buf,
    size_t out_cap,
    size_t *out_len,
    ShLinkDecoded *out_dec,
    ShLinkFanoutTarget *targets_buf,
    uint32_t max_targets,
    int timeout_ms)
{
    if (!link || !link->connected || link->fd < 0 || !out_buf || out_cap == 0u || !out_len) {
        return SH_CPROXY_ERR_ARGS;
    }
    *out_len = 0u;

    CProxyBuf rx = { link->rx_buf, link->rx_cap, link->rx_len, link->rx_pos };
    int64_t deadline_ms = cproxy_mono_ms() + (int64_t)cproxy_norm_timeout(timeout_ms);
    uint8_t opcode = 0u;
    size_t flen = 0u;
    ShClusterProxyStatus st = ws_recv_message(
        link->fd, &rx, &opcode, out_buf, out_cap, &flen, deadline_ms);
    link->rx_buf = rx.data;
    link->rx_cap = rx.cap;
    link->rx_len = rx.len;
    link->rx_pos = rx.pos;
    if (st != SH_CPROXY_OK) return st;

    if (opcode != SH_WS_OP_BIN) return SH_CPROXY_ERR_PROTO;
    *out_len = flen;

    if (out_dec) {
        ShLinkStatus lst = sh_link_decode(
            out_buf, flen, SH_LINK_FROM_COORDINATOR, out_dec, targets_buf, max_targets);
        if (lst != SH_LINK_OK) return SH_CPROXY_ERR_PROTO;
    }
    return SH_CPROXY_OK;
}

SH_API void sh_cluster_link_close(ShClusterLink *link) {
    if (!link) return;
    if (link->fd >= 0) {
        if (link->connected) ws_send_close_best_effort(link->fd);
        close(link->fd);
    }
    free(link->rx_buf);
    memset(link, 0, sizeof(*link));
    link->fd = -1;
}

/* =========================================================================
 * 3. Game-Node Ticket Bind WS Client (GET /_cluster/game)
 * ========================================================================= */

SH_API ShClusterProxyStatus sh_cluster_game_send(
    ShClusterGameConn *conn,
    const char *json,
    size_t json_len,
    int timeout_ms)
{
    if (!conn || !conn->connected || conn->fd < 0 || !json || json_len == 0u) {
        return SH_CPROXY_ERR_ARGS;
    }
    int64_t deadline_ms = cproxy_mono_ms() + (int64_t)cproxy_norm_timeout(timeout_ms);
    return ws_send_masked_frame(conn->fd, SH_WS_OP_TEXT, (const uint8_t *)json, json_len, deadline_ms);
}

SH_API ShClusterProxyStatus sh_cluster_game_recv(
    ShClusterGameConn *conn,
    char *out_json,
    size_t out_cap,
    size_t *out_len,
    int timeout_ms)
{
    if (!conn || !conn->connected || conn->fd < 0 || !out_json || out_cap < 2u || !out_len) {
        return SH_CPROXY_ERR_ARGS;
    }
    *out_len = 0u;
    out_json[0] = '\0';

    CProxyBuf rx = { conn->rx_buf, conn->rx_cap, conn->rx_len, conn->rx_pos };
    int64_t deadline_ms = cproxy_mono_ms() + (int64_t)cproxy_norm_timeout(timeout_ms);
    uint8_t opcode = 0u;
    size_t flen = 0u;
    ShClusterProxyStatus st = ws_recv_message(
        conn->fd, &rx, &opcode, (uint8_t *)out_json, out_cap - 1u, &flen, deadline_ms);
    conn->rx_buf = rx.data;
    conn->rx_cap = rx.cap;
    conn->rx_len = rx.len;
    conn->rx_pos = rx.pos;
    if (st != SH_CPROXY_OK) return st;

    if (opcode != SH_WS_OP_TEXT) return SH_CPROXY_ERR_PROTO;
    out_json[flen] = '\0';
    *out_len = flen;
    return SH_CPROXY_OK;
}

SH_API void sh_cluster_game_close(ShClusterGameConn *conn) {
    if (!conn) return;
    if (conn->fd >= 0) {
        if (conn->connected) ws_send_close_best_effort(conn->fd);
        close(conn->fd);
    }
    free(conn->rx_buf);
    memset(conn, 0, sizeof(*conn));
    conn->fd = -1;
}

SH_API ShClusterProxyStatus sh_cluster_game_connect_and_bind(
    ShClusterGameConn *conn,
    const char *host,
    uint16_t port,
    const char *ticket,
    int timeout_ms,
    ShClusterBindInfo *out_info)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (!conn || !host || host[0] == '\0' || port == 0u || !ticket || ticket[0] == '\0') {
        return SH_CPROXY_ERR_ARGS;
    }
    memset(conn, 0, sizeof(*conn));
    conn->fd = -1;

    int64_t deadline_ms = cproxy_mono_ms() + (int64_t)cproxy_norm_timeout(timeout_ms);
    CProxyBuf rx;
    int fd = -1;
    ShClusterProxyStatus st = ws_handshake_connect(
        host, port, "/_cluster/game", "sp.plain", NULL, NULL, NULL,
        deadline_ms, &fd, &rx, NULL);
    if (st != SH_CPROXY_OK) return st;

    conn->fd = fd;
    conn->rx_buf = rx.data;
    conn->rx_cap = rx.cap;
    conn->rx_len = rx.len;
    conn->rx_pos = rx.pos;
    conn->connected = true;

    /* Build safe JSON cluster.bind command */
    char bind_cmd[SH_TICKET_MAX_BYTES + 128u];
    size_t pos = 0u;
    const char *pfx = "{\"t\":\"cluster.bind\",\"ticket\":\"";
    size_t pfx_len = strlen(pfx);
    memcpy(bind_cmd, pfx, pfx_len);
    pos = pfx_len;
    if (!cproxy_json_escape_append(bind_cmd, sizeof(bind_cmd) - 16u, &pos, ticket)) {
        sh_cluster_game_close(conn);
        return SH_CPROXY_ERR_ARGS;
    }
    int tail = snprintf(bind_cmd + pos, sizeof(bind_cmd) - pos, "\",\"rid\":1}");
    if (tail <= 0 || pos + (size_t)tail >= sizeof(bind_cmd)) {
        sh_cluster_game_close(conn);
        return SH_CPROXY_ERR_ARGS;
    }
    pos += (size_t)tail;

    int rem = cproxy_remaining_ms(deadline_ms);
    if (rem <= 0) {
        sh_cluster_game_close(conn);
        return SH_CPROXY_ERR_TIMEOUT;
    }
    st = sh_cluster_game_send(conn, bind_cmd, pos, rem);
    if (st != SH_CPROXY_OK) {
        sh_cluster_game_close(conn);
        return st;
    }

    ShClusterBindInfo info;
    memset(&info, 0, sizeof(info));
    info.seat = -1;

    char msg[65536];
    for (int iter = 0; iter < 32 && !(info.bound && info.started); iter++) {
        rem = cproxy_remaining_ms(deadline_ms);
        if (rem <= 0) {
            sh_cluster_game_close(conn);
            if (out_info) *out_info = info;
            return SH_CPROXY_ERR_TIMEOUT;
        }
        size_t mlen = 0u;
        st = sh_cluster_game_recv(conn, msg, sizeof(msg), &mlen, rem);
        if (st != SH_CPROXY_OK) {
            sh_cluster_game_close(conn);
            if (out_info) *out_info = info;
            return st;
        }

        char mtype[64] = "";
        if (!cproxy_json_get_string(msg, mlen, "t", mtype, sizeof(mtype))) continue;

        if (strcmp(mtype, "error") == 0 || strcmp(mtype, "err") == 0) {
            (void)cproxy_json_get_string(msg, mlen, "code", info.err_code, sizeof(info.err_code));
            if (info.err_code[0] == '\0') {
                (void)cproxy_json_get_string(msg, mlen, "err", info.err_code, sizeof(info.err_code));
            }
            if (out_info) *out_info = info;
            sh_cluster_game_close(conn);
            return SH_CPROXY_ERR_BIND;
        }
        if (strcmp(mtype, "cluster.bound") == 0) {
            int64_t mid = 0, seat = 0;
            if (cproxy_json_get_i64(msg, mlen, "matchId", &mid) && mid >= 0) {
                info.match_id = (uint32_t)mid;
            }
            if (cproxy_json_get_i64(msg, mlen, "seat", &seat)) {
                info.seat = (int32_t)seat;
            }
            info.bound = true;
        } else if (strcmp(mtype, "cluster.started") == 0) {
            int64_t mid = 0;
            if (cproxy_json_get_i64(msg, mlen, "matchId", &mid) && mid >= 0 && info.match_id == 0u) {
                info.match_id = (uint32_t)mid;
            }
            info.started = true;
        }
    }

    if (!(info.bound && info.started)) {
        if (out_info) *out_info = info;
        sh_cluster_game_close(conn);
        return SH_CPROXY_ERR_BIND;
    }

    conn->match_id = info.match_id;
    conn->seat = info.seat;
    if (out_info) *out_info = info;
    return SH_CPROXY_OK;
}

/* =========================================================================
 * 4. Ingress Upstream Router (ShClusterRouter)
 * ========================================================================= */

SH_API bool sh_cluster_router_init(
    ShClusterRouter *router,
    const char *cluster_secret,
    int timeout_ms)
{
    if (!router || !cluster_secret || cluster_secret[0] == '\0') return false;
    memset(router, 0, sizeof(*router));
    if (!sh_cluster_derive_key(cluster_secret, router->cluster_key, &router->cluster_key_len)) {
        return false;
    }
    router->timeout_ms = cproxy_norm_timeout(timeout_ms);
    return true;
}

SH_API void sh_cluster_router_destroy(ShClusterRouter *router) {
    if (!router) return;
    for (uint32_t i = 0u; i < router->node_count && i < SH_CPROXY_MAX_NODES; i++) {
        sh_rpc_auth_destroy(&router->nodes[i].rpc_auth);
        sh_link_auth_destroy(&router->nodes[i].link_auth);
    }
    cproxy_zero_mem(router, sizeof(*router));
}

SH_API int32_t sh_cluster_router_add_node(
    ShClusterRouter *router,
    ShClusterNodeKind kind,
    const char *host,
    uint16_t port,
    const char *node_id)
{
    if (!router || router->cluster_key_len < SH_SHA256_DIGEST_SIZE) return -1;
    if (!host || host[0] == '\0' || port == 0u || !node_id || node_id[0] == '\0') return -1;
    if (router->node_count >= SH_CPROXY_MAX_NODES) return -1;
    if (strlen(host) >= SH_CPROXY_HOST_MAX || strlen(node_id) >= SH_CPROXY_NODE_ID_MAX) return -1;

    uint32_t idx = router->node_count;
    ShClusterNode *node = &router->nodes[idx];
    memset(node, 0, sizeof(*node));
    node->kind = kind;
    snprintf(node->host, sizeof(node->host), "%s", host);
    node->port = port;
    snprintf(node->node_id, sizeof(node->node_id), "%s", node_id);

    if (!sh_rpc_auth_init(&node->rpc_auth, router->cluster_key, router->cluster_key_len,
                          node->node_id, SH_RPC_DEFAULT_MAX_AGE_MS,
                          SH_RPC_DEFAULT_MAX_FUTURE_MS, 64u)) {
        memset(node, 0, sizeof(*node));
        return -1;
    }
    if (!sh_link_auth_init(&node->link_auth, router->cluster_key, router->cluster_key_len,
                           node->node_id, SH_RPC_DEFAULT_MAX_AGE_MS,
                           SH_RPC_DEFAULT_MAX_FUTURE_MS, 64u)) {
        sh_rpc_auth_destroy(&node->rpc_auth);
        memset(node, 0, sizeof(*node));
        return -1;
    }

    router->node_count++;
    return (int32_t)idx;
}

SH_API ShClusterProxyStatus sh_cluster_router_probe_node(
    ShClusterRouter *router,
    uint32_t node_idx)
{
    if (!router || node_idx >= router->node_count) return SH_CPROXY_ERR_ARGS;
    ShClusterNode *node = &router->nodes[node_idx];

    static const char HEALTH_REQ[] = "{\"method\":\"health\"}";
    char resp_buf[1024];
    ShClusterRpcResponse rpc_resp;
    ShClusterProxyStatus st = sh_cluster_rpc_call(
        node->host, node->port, SH_RPC_PATH, &node->rpc_auth,
        HEALTH_REQ, sizeof(HEALTH_REQ) - 1u, router->timeout_ms,
        resp_buf, sizeof(resp_buf), &rpc_resp);

    node->last_health_ms = cproxy_now_ms();

    if (st != SH_CPROXY_OK || rpc_resp.http_status != 200) {
        node->healthy = false;
        node->consecutive_failures++;
        return (st != SH_CPROXY_OK) ? st
               : ((rpc_resp.http_status == 401 || rpc_resp.http_status == 403)
                      ? SH_CPROXY_ERR_AUTH
                      : SH_CPROXY_ERR_HTTP);
    }

    bool ok = false;
    if (!cproxy_json_get_bool(resp_buf, rpc_resp.body_len, "ok", &ok) || !ok) {
        node->healthy = false;
        node->consecutive_failures++;
        return SH_CPROXY_ERR_PROTO;
    }

    bool maint = false;
    (void)cproxy_json_get_bool(resp_buf, rpc_resp.body_len, "maintenance", &maint);
    int64_t online = 0, rooms = 0, active_matches = 0;
    (void)cproxy_json_get_i64(resp_buf, rpc_resp.body_len, "online", &online);
    (void)cproxy_json_get_i64(resp_buf, rpc_resp.body_len, "rooms", &rooms);
    (void)cproxy_json_get_i64(resp_buf, rpc_resp.body_len, "activeMatches", &active_matches);

    node->healthy = true;
    node->maintenance = maint;
    node->online = (online > 0) ? (uint32_t)online : 0u;
    node->rooms = (rooms > 0) ? (uint32_t)rooms : 0u;
    node->active_matches = (active_matches > 0) ? (uint32_t)active_matches : 0u;
    node->consecutive_failures = 0u;
    return SH_CPROXY_OK;
}

SH_API uint32_t sh_cluster_router_probe_all(ShClusterRouter *router) {
    if (!router) return 0u;
    uint32_t healthy = 0u;
    for (uint32_t i = 0u; i < router->node_count; i++) {
        if (sh_cluster_router_probe_node(router, i) == SH_CPROXY_OK) {
            healthy++;
        }
    }
    return healthy;
}

SH_API ShClusterProxyStatus sh_cluster_router_select_game_node(
    ShClusterRouter *router,
    uint32_t *out_node_idx)
{
    if (!router || !out_node_idx) return SH_CPROXY_ERR_ARGS;

    bool found = false;
    uint32_t best_idx = 0u;
    uint32_t best_matches = UINT32_MAX;
    uint32_t best_online = UINT32_MAX;

    uint32_t n = router->node_count;
    for (uint32_t off = 0u; off < n; off++) {
        uint32_t i = (router->rr_cursor + off) % n;
        const ShClusterNode *cand = &router->nodes[i];
        if (cand->kind != SH_CNODE_GAME_NODE) continue;
        if (!cand->healthy || cand->maintenance) continue;

        if (!found ||
            cand->active_matches < best_matches ||
            (cand->active_matches == best_matches && cand->online < best_online)) {
            found = true;
            best_idx = i;
            best_matches = cand->active_matches;
            best_online = cand->online;
        }
    }

    if (!found) return SH_CPROXY_ERR_NO_NODE;
    *out_node_idx = best_idx;
    if (n > 0u) router->rr_cursor = (best_idx + 1u) % n;
    return SH_CPROXY_OK;
}

static bool cproxy_append_lit(char *dst, size_t cap, size_t *pos, const char *lit) {
    size_t n = strlen(lit);
    if (*pos + n >= cap) return false;
    memcpy(dst + *pos, lit, n);
    *pos += n;
    dst[*pos] = '\0';
    return true;
}

static bool cproxy_append_json_str_field(
    char *dst, size_t cap, size_t *pos, bool *first, const char *key, const char *val)
{
    if (!val || val[0] == '\0') return true;
    if (!*first && !cproxy_append_lit(dst, cap, pos, ",")) return false;
    *first = false;
    if (!cproxy_append_lit(dst, cap, pos, "\"")) return false;
    if (!cproxy_append_lit(dst, cap, pos, key)) return false;
    if (!cproxy_append_lit(dst, cap, pos, "\":\"")) return false;
    if (!cproxy_json_escape_append(dst, cap, pos, val)) return false;
    return cproxy_append_lit(dst, cap, pos, "\"");
}

static bool cproxy_append_json_i64_field(
    char *dst, size_t cap, size_t *pos, bool *first, const char *key, int64_t val)
{
    char tmp[96];
    int n = snprintf(tmp, sizeof(tmp), "%s\"%s\":%" PRId64, *first ? "" : ",", key, val);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return false;
    *first = false;
    return cproxy_append_lit(dst, cap, pos, tmp);
}

SH_API ShClusterProxyStatus sh_cluster_router_prepare_match(
    ShClusterRouter *router,
    const ShClusterProxyPrepareReq *req,
    ShClusterHandoff *out_handoff)
{
    if (out_handoff) memset(out_handoff, 0, sizeof(*out_handoff));
    if (!router || !out_handoff) return SH_CPROXY_ERR_ARGS;

    uint32_t target_idx = 0u;
    if (req && req->preferred_node_id && req->preferred_node_id[0] != '\0') {
        bool matched = false;
        for (uint32_t i = 0u; i < router->node_count; i++) {
            const ShClusterNode *cand = &router->nodes[i];
            if (cand->kind == SH_CNODE_GAME_NODE &&
                cand->healthy && !cand->maintenance &&
                strcmp(cand->node_id, req->preferred_node_id) == 0) {
                target_idx = i;
                matched = true;
                break;
            }
        }
        if (!matched) return SH_CPROXY_ERR_NO_NODE;
    } else {
        ShClusterProxyStatus sel = sh_cluster_router_select_game_node(router, &target_idx);
        if (sel != SH_CPROXY_OK) return sel;
    }

    ShClusterNode *node = &router->nodes[target_idx];

    char req_json[2048];
    size_t pos = 0u;
    bool first = true;
    if (!cproxy_append_lit(req_json, sizeof(req_json), &pos, "{")) return SH_CPROXY_ERR_ARGS;

    if (req) {
        if (req->match_id > 0u &&
            !cproxy_append_json_i64_field(req_json, sizeof(req_json), &pos, &first,
                                          "matchId", (int64_t)req->match_id)) {
            return SH_CPROXY_ERR_ARGS;
        }
        if (!cproxy_append_json_str_field(req_json, sizeof(req_json), &pos, &first,
                                          "sessionId", req->session_id) ||
            !cproxy_append_json_str_field(req_json, sizeof(req_json), &pos, &first,
                                          "playerName", req->player_name) ||
            !cproxy_append_json_str_field(req_json, sizeof(req_json), &pos, &first,
                                          "mode", req->mode) ||
            !cproxy_append_json_str_field(req_json, sizeof(req_json), &pos, &first,
                                          "difficulty", req->difficulty) ||
            !cproxy_append_json_str_field(req_json, sizeof(req_json), &pos, &first,
                                          "roomCode", req->room_code) ||
            !cproxy_append_json_str_field(req_json, sizeof(req_json), &pos, &first,
                                          "assignmentId", req->assignment_id)) {
            return SH_CPROXY_ERR_ARGS;
        }
        if (req->bots > 0 &&
            !cproxy_append_json_i64_field(req_json, sizeof(req_json), &pos, &first,
                                          "bots", (int64_t)req->bots)) {
            return SH_CPROXY_ERR_ARGS;
        }
        if (req->max_rounds > 0 &&
            !cproxy_append_json_i64_field(req_json, sizeof(req_json), &pos, &first,
                                          "maxRounds", (int64_t)req->max_rounds)) {
            return SH_CPROXY_ERR_ARGS;
        }
        if ((req->has_boss_round || req->boss_round > 0) &&
            !cproxy_append_json_i64_field(req_json, sizeof(req_json), &pos, &first,
                                          "bossRound", (int64_t)req->boss_round)) {
            return SH_CPROXY_ERR_ARGS;
        }
        if (req->result_ms > 0 &&
            !cproxy_append_json_i64_field(req_json, sizeof(req_json), &pos, &first,
                                          "resultMs", (int64_t)req->result_ms)) {
            return SH_CPROXY_ERR_ARGS;
        }
    }

    if (!cproxy_append_lit(req_json, sizeof(req_json), &pos, "}")) return SH_CPROXY_ERR_ARGS;

    char resp_buf[SH_TICKET_MAX_BYTES + 1024u];
    ShClusterRpcResponse rpc_resp;
    ShClusterProxyStatus st = sh_cluster_rpc_call(
        node->host, node->port, SH_RPC_PREPARE_PATH, &node->rpc_auth,
        req_json, pos, router->timeout_ms,
        resp_buf, sizeof(resp_buf), &rpc_resp);
    if (st != SH_CPROXY_OK) return st;
    if (rpc_resp.http_status != 200) {
        return (rpc_resp.http_status == 401 || rpc_resp.http_status == 403)
                   ? SH_CPROXY_ERR_AUTH
                   : SH_CPROXY_ERR_HTTP;
    }

    bool ok = false;
    if (!cproxy_json_get_bool(resp_buf, rpc_resp.body_len, "ok", &ok) || !ok) {
        return SH_CPROXY_ERR_PROTO;
    }

    int64_t mid = 0, ridx = 0;
    if (!cproxy_json_get_i64(resp_buf, rpc_resp.body_len, "matchId", &mid) || mid <= 0) {
        return SH_CPROXY_ERR_PROTO;
    }
    (void)cproxy_json_get_i64(resp_buf, rpc_resp.body_len, "roomIdx", &ridx);

    if (!cproxy_json_get_string(resp_buf, rpc_resp.body_len, "ticket",
                                out_handoff->ticket, sizeof(out_handoff->ticket)) ||
        out_handoff->ticket[0] == '\0') {
        return SH_CPROXY_ERR_PROTO;
    }
    (void)cproxy_json_get_string(resp_buf, rpc_resp.body_len, "roomCode",
                                 out_handoff->room_code, sizeof(out_handoff->room_code));
    (void)cproxy_json_get_string(resp_buf, rpc_resp.body_len, "assignmentId",
                                 out_handoff->assignment_id, sizeof(out_handoff->assignment_id));

    snprintf(out_handoff->host, sizeof(out_handoff->host), "%s", node->host);
    out_handoff->port = node->port;
    snprintf(out_handoff->node_id, sizeof(out_handoff->node_id), "%s", node->node_id);
    out_handoff->match_id = (uint32_t)mid;
    out_handoff->room_idx = (int32_t)ridx;

    /* Optimistically bump active_matches so rapid consecutive prepares balance evenly */
    node->active_matches++;
    return SH_CPROXY_OK;
}

SH_API ShClusterProxyStatus sh_cluster_router_connect_coordinator_link(
    const ShClusterRouter *router,
    uint32_t coord_idx,
    ShClusterLink *out_link)
{
    if (!router || coord_idx >= router->node_count || !out_link) return SH_CPROXY_ERR_ARGS;
    const ShClusterNode *node = &router->nodes[coord_idx];
    if (node->kind != SH_CNODE_COORDINATOR) return SH_CPROXY_ERR_ARGS;
    return sh_cluster_link_connect(out_link, node->host, node->port, &node->link_auth, router->timeout_ms);
}

SH_API const ShClusterNode *sh_cluster_router_get_node(
    const ShClusterRouter *router,
    uint32_t node_idx)
{
    if (!router || node_idx >= router->node_count) return NULL;
    return &router->nodes[node_idx];
}

SH_API uint32_t sh_cluster_router_healthy_count(
    const ShClusterRouter *router,
    ShClusterNodeKind kind)
{
    if (!router) return 0u;
    uint32_t cnt = 0u;
    for (uint32_t i = 0u; i < router->node_count; i++) {
        if (router->nodes[i].kind == kind &&
            router->nodes[i].healthy &&
            !router->nodes[i].maintenance) {
            cnt++;
        }
    }
    return cnt;
}
