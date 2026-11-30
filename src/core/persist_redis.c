#define _GNU_SOURCE

#include "stronghold/sh_persist.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* =========================================================================
 * Internal Constants & Helpers
 * ========================================================================= */

#define SH_RESP_LINE_INIT_CAP  256u
#define SH_RESP_LINE_MAX_CAP   (1024u * 1024u)
#define SH_REDIS_RX_BUF_CAP    16384u
#define SH_PERSIST_KEY_MAX     512u
#define SH_PERSIST_ID_MAX      200u
#define SH_PERSIST_URL_MAX     1024u

static inline int64_t persist_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static inline int64_t persist_mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static void copy_err_msg(char *dst, size_t dst_cap, const char *src, size_t src_len) {
    if (!dst || dst_cap == 0) return;
    if (!src || src_len == 0) {
        dst[0] = '\0';
        return;
    }
    size_t n = src_len < (dst_cap - 1u) ? src_len : (dst_cap - 1u);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static bool pct_decode(const char *src, size_t src_len, char *dst, size_t dst_cap, size_t *out_len) {
    size_t out = 0;
    for (size_t i = 0; i < src_len; i++) {
        char ch = src[i];
        if (ch == '%') {
            if (i + 2u >= src_len) return false;
            int hi = hex_val(src[i + 1u]);
            int lo = hex_val(src[i + 2u]);
            if (hi < 0 || lo < 0) return false;
            ch = (char)((hi << 4) | lo);
            if (ch == '\0' || ch == '\r' || ch == '\n') return false;
            i += 2u;
        }
        if (out + 1u >= dst_cap) return false;
        dst[out++] = ch;
    }
    dst[out] = '\0';
    if (out_len) *out_len = out;
    return true;
}

static bool parse_i64_strict(const char *s, size_t len, int64_t *out) {
    if (!s || len == 0 || !out) return false;
    size_t i = 0;
    bool neg = false;
    if (s[0] == '-') {
        neg = true;
        i = 1;
        if (len == 1) return false;
    }
    uint64_t acc = 0;
    uint64_t limit = neg ? ((uint64_t)INT64_MAX + 1u) : (uint64_t)INT64_MAX;
    for (; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < '0' || c > '9') return false;
        uint64_t d = (uint64_t)(c - '0');
        if (acc > (limit - d) / 10u) return false;
        acc = acc * 10u + d;
    }
    if (neg) {
        if (acc == (uint64_t)INT64_MAX + 1u) {
            *out = INT64_MIN;
        } else {
            *out = -(int64_t)acc;
        }
    } else {
        *out = (int64_t)acc;
    }
    return true;
}

static bool parse_u16_strict(const char *s, size_t len, uint16_t *out) {
    int64_t v = 0;
    if (!parse_i64_strict(s, len, &v)) return false;
    if (v < 0 || v > 65535) return false;
    *out = (uint16_t)v;
    return true;
}

static size_t u64_decimal_len(uint64_t v) {
    size_t n = 1;
    while (v >= 10u) {
        v /= 10u;
        n++;
    }
    return n;
}

/* =========================================================================
 * Error Strings & Memory Helpers
 * ========================================================================= */

SH_API const char *sh_persist_err_str(int err) {
    switch (err) {
        case SH_PERSIST_OK:               return "ok";
        case SH_PERSIST_ERR_INVALID:      return "invalid argument";
        case SH_PERSIST_ERR_NOMEM:        return "out of memory";
        case SH_PERSIST_ERR_CONNECT:      return "connection failed";
        case SH_PERSIST_ERR_IO:           return "io error";
        case SH_PERSIST_ERR_TIMEOUT:      return "timeout";
        case SH_PERSIST_ERR_PROTO:        return "resp2 protocol error";
        case SH_PERSIST_ERR_REDIS:        return "redis error reply";
        case SH_PERSIST_ERR_NOT_FOUND:    return "not found";
        case SH_PERSIST_ERR_TOO_LARGE:    return "payload too large";
        case SH_PERSIST_ERR_UNCONFIGURED: return "backend unconfigured";
        default:                          return "unknown error";
    }
}

SH_API void sh_persist_free(void *ptr) {
    free(ptr);
}

SH_API void sh_persist_kv_list_free(ShPersistKv *items, size_t count) {
    if (!items) return;
    for (size_t i = 0; i < count; i++) {
        free(items[i].key);
        free(items[i].val);
    }
    free(items);
}

/* =========================================================================
 * URL Parser: redis://[user:pass@]host[:port][/db]
 * ========================================================================= */

SH_API int sh_redis_parse_url(const char *url, ShRedisUrl *out_url) {
    if (!url || !out_url) return SH_PERSIST_ERR_INVALID;
    memset(out_url, 0, sizeof(*out_url));
    out_url->port = SH_REDIS_DEFAULT_PORT;
    out_url->db = 0;

    for (const char *c = url; *c; c++) {
        if (*c == '\r' || *c == '\n') return SH_PERSIST_ERR_INVALID;
    }

    const char *p = NULL;
    if (strncmp(url, "redis://", 8) == 0) {
        p = url + 8;
    } else if (strncmp(url, "valkey://", 9) == 0) {
        p = url + 9;
    } else {
        return SH_PERSIST_ERR_INVALID;
    }

    const char *slash = strchr(p, '/');
    const char *qmark = strchr(p, '?');
    const char *auth_end = p + strlen(p);
    if (slash && slash < auth_end) auth_end = slash;
    if (qmark && qmark < auth_end) auth_end = qmark;

    size_t auth_len = (size_t)(auth_end - p);
    if (auth_len == 0) return SH_PERSIST_ERR_INVALID;

    /* Split optional userinfo@hostport using the last '@' inside authority. */
    const char *at = NULL;
    for (const char *c = p; c < auth_end; c++) {
        if (*c == '@') at = c;
    }

    const char *hostport = p;
    size_t hostport_len = auth_len;

    if (at) {
        size_t ui_len = (size_t)(at - p);
        if (ui_len == 0) return SH_PERSIST_ERR_INVALID;

        const char *colon = memchr(p, ':', ui_len);
        if (colon) {
            size_t ulen = (size_t)(colon - p);
            size_t plen = (size_t)(at - (colon + 1));
            if (ulen == 0 && plen == 0) return SH_PERSIST_ERR_INVALID;
            if (ulen > 0) {
                if (!pct_decode(p, ulen, out_url->username, sizeof(out_url->username), NULL)) {
                    return SH_PERSIST_ERR_INVALID;
                }
            }
            if (plen > 0) {
                if (!pct_decode(colon + 1, plen, out_url->password, sizeof(out_url->password), NULL)) {
                    return SH_PERSIST_ERR_INVALID;
                }
            }
        } else {
            if (!pct_decode(p, ui_len, out_url->password, sizeof(out_url->password), NULL)) {
                return SH_PERSIST_ERR_INVALID;
            }
        }
        out_url->has_auth = true;
        hostport = at + 1;
        hostport_len = (size_t)(auth_end - hostport);
    }

    if (hostport_len == 0) return SH_PERSIST_ERR_INVALID;

    /* Parse host and optional :port (supporting bracketed IPv6). */
    const char *host_start = hostport;
    size_t host_len = 0;
    const char *port_start = NULL;
    size_t port_len = 0;

    if (hostport[0] == '[') {
        const char *rb = memchr(hostport, ']', hostport_len);
        if (!rb || rb == hostport + 1) return SH_PERSIST_ERR_INVALID;
        host_start = hostport + 1;
        host_len = (size_t)(rb - host_start);
        size_t consumed = (size_t)((rb + 1) - hostport);
        if (consumed < hostport_len) {
            if (hostport[consumed] != ':') return SH_PERSIST_ERR_INVALID;
            port_start = hostport + consumed + 1;
            port_len = hostport_len - consumed - 1;
            if (port_len == 0) return SH_PERSIST_ERR_INVALID;
        }
    } else {
        const char *colon = memchr(hostport, ':', hostport_len);
        if (colon) {
            /* Disallow extra unbracketed colons. */
            if (memchr(colon + 1, ':', (size_t)((hostport + hostport_len) - (colon + 1))) != NULL) {
                return SH_PERSIST_ERR_INVALID;
            }
            host_len = (size_t)(colon - hostport);
            port_start = colon + 1;
            port_len = hostport_len - host_len - 1;
            if (port_len == 0) return SH_PERSIST_ERR_INVALID;
        } else {
            host_len = hostport_len;
        }
    }

    if (host_len == 0 || host_len >= sizeof(out_url->host)) {
        return SH_PERSIST_ERR_INVALID;
    }
    memcpy(out_url->host, host_start, host_len);
    out_url->host[host_len] = '\0';

    if (port_start) {
        uint16_t parsed_port = 0;
        if (!parse_u16_strict(port_start, port_len, &parsed_port) || parsed_port == 0) {
            return SH_PERSIST_ERR_INVALID;
        }
        out_url->port = parsed_port;
    }

    /* Optional /db path component. */
    if (slash && (!qmark || slash < qmark)) {
        const char *db_start = slash + 1;
        const char *db_end = qmark ? qmark : (db_start + strlen(db_start));
        const char *next_slash = memchr(db_start, '/', (size_t)(db_end - db_start));
        if (next_slash) db_end = next_slash;
        size_t db_len = (size_t)(db_end - db_start);
        if (db_len > 0) {
            uint16_t parsed_db = 0;
            if (!parse_u16_strict(db_start, db_len, &parsed_db)) {
                return SH_PERSIST_ERR_INVALID;
            }
            out_url->db = (int)parsed_db;
        }
    }

    return SH_PERSIST_OK;
}

/* =========================================================================
 * RESP2 Value Management & Command Encoder
 * ========================================================================= */

SH_API void sh_resp_value_free(ShRespValue *val) {
    if (!val) return;
    if (val->type == SH_RESP_ARRAY && val->elems) {
        for (size_t i = 0; i < val->count; i++) {
            sh_resp_value_free(&val->elems[i]);
        }
        free(val->elems);
    } else {
        free(val->str);
    }
    memset(val, 0, sizeof(*val));
}

SH_API int sh_resp_encode_cmd(size_t argc,
                              const char *const *argv,
                              const size_t *argv_len,
                              uint8_t **out_buf,
                              size_t *out_len) {
    if (argc == 0 || !argv || !out_buf || !out_len) return SH_PERSIST_ERR_INVALID;
    *out_buf = NULL;
    *out_len = 0;

    /* Compute total serialized byte length. */
    size_t total = 1u + u64_decimal_len((uint64_t)argc) + 2u; /* *<argc>\r\n */
    for (size_t i = 0; i < argc; i++) {
        size_t alen = 0;
        if (argv_len) {
            alen = argv_len[i];
            if (alen > 0 && !argv[i]) return SH_PERSIST_ERR_INVALID;
        } else {
            if (!argv[i]) return SH_PERSIST_ERR_INVALID;
            alen = strlen(argv[i]);
        }
        if (alen > SH_REDIS_MAX_BULK_BYTES) return SH_PERSIST_ERR_TOO_LARGE;

        size_t part = 1u + u64_decimal_len((uint64_t)alen) + 2u + alen + 2u;
        if (part > SIZE_MAX - total - 1u) return SH_PERSIST_ERR_TOO_LARGE;
        total += part;
    }

    uint8_t *buf = (uint8_t *)malloc(total + 1u);
    if (!buf) return SH_PERSIST_ERR_NOMEM;

    size_t off = 0;
    int n = snprintf((char *)buf + off, total + 1u - off, "*%zu\r\n", argc);
    if (n <= 0) {
        free(buf);
        return SH_PERSIST_ERR_IO;
    }
    off += (size_t)n;

    for (size_t i = 0; i < argc; i++) {
        size_t alen = argv_len ? argv_len[i] : strlen(argv[i]);
        n = snprintf((char *)buf + off, total + 1u - off, "$%zu\r\n", alen);
        if (n <= 0) {
            free(buf);
            return SH_PERSIST_ERR_IO;
        }
        off += (size_t)n;
        if (alen > 0) {
            memcpy(buf + off, argv[i], alen);
            off += alen;
        }
        buf[off++] = '\r';
        buf[off++] = '\n';
    }
    buf[off] = '\0';

    *out_buf = buf;
    *out_len = off;
    return SH_PERSIST_OK;
}

/* =========================================================================
 * O(N) Streaming RESP2 Parser
 * ========================================================================= */

typedef enum RespParseState {
    RESP_ST_TYPE = 0,
    RESP_ST_LINE,
    RESP_ST_BULK_DATA,
    RESP_ST_BULK_CR,
    RESP_ST_BULK_LF
} RespParseState;

typedef struct RespArrayFrame {
    ShRespValue *arr;
    size_t       index;
    size_t       count;
} RespArrayFrame;

struct ShRespParser {
    RespParseState state;
    char           cur_prefix;
    char          *line_buf;
    size_t         line_len;
    size_t         line_cap;
    bool           line_saw_cr;

    size_t         bulk_expected;
    size_t         bulk_received;

    ShRespValue    root;
    bool           has_root;
    RespArrayFrame stack[SH_REDIS_MAX_DEPTH];
    size_t         depth;
};

static inline ShRespValue *resp_parser_target(ShRespParser *p) {
    if (p->depth == 0) return &p->root;
    RespArrayFrame *f = &p->stack[p->depth - 1u];
    return &f->arr->elems[f->index];
}

static bool resp_parser_finish_value(ShRespParser *p) {
    while (p->depth > 0) {
        RespArrayFrame *f = &p->stack[p->depth - 1u];
        f->index++;
        if (f->index < f->count) {
            p->state = RESP_ST_TYPE;
            return false;
        }
        p->depth--;
    }
    p->state = RESP_ST_TYPE;
    return true;
}

static int resp_parser_append_line(ShRespParser *p, char c) {
    if (p->line_len + 1u >= p->line_cap) {
        size_t new_cap = p->line_cap ? (p->line_cap * 2u) : SH_RESP_LINE_INIT_CAP;
        if (new_cap > SH_RESP_LINE_MAX_CAP) {
            if (p->line_cap >= SH_RESP_LINE_MAX_CAP) return SH_PERSIST_ERR_PROTO;
            new_cap = SH_RESP_LINE_MAX_CAP;
        }
        char *nb = (char *)realloc(p->line_buf, new_cap);
        if (!nb) return SH_PERSIST_ERR_NOMEM;
        p->line_buf = nb;
        p->line_cap = new_cap;
    }
    p->line_buf[p->line_len++] = c;
    p->line_buf[p->line_len] = '\0';
    return SH_PERSIST_OK;
}

SH_API ShRespParser *sh_resp_parser_create(void) {
    ShRespParser *p = (ShRespParser *)calloc(1, sizeof(ShRespParser));
    if (!p) return NULL;
    p->line_buf = (char *)malloc(SH_RESP_LINE_INIT_CAP);
    if (!p->line_buf) {
        free(p);
        return NULL;
    }
    p->line_cap = SH_RESP_LINE_INIT_CAP;
    p->line_buf[0] = '\0';
    return p;
}

SH_API void sh_resp_parser_reset(ShRespParser *p) {
    if (!p) return;
    if (p->has_root) {
        sh_resp_value_free(&p->root);
        p->has_root = false;
    }
    p->state = RESP_ST_TYPE;
    p->cur_prefix = '\0';
    p->line_len = 0;
    p->line_saw_cr = false;
    if (p->line_buf) p->line_buf[0] = '\0';
    p->bulk_expected = 0;
    p->bulk_received = 0;
    p->depth = 0;
}

SH_API void sh_resp_parser_destroy(ShRespParser *p) {
    if (!p) return;
    sh_resp_parser_reset(p);
    free(p->line_buf);
    free(p);
}

static int resp_parser_commit_line(ShRespParser *p, bool *out_done) {
    *out_done = false;
    ShRespValue *dst = resp_parser_target(p);
    const char *line = p->line_buf;
    size_t llen = p->line_len;

    switch (p->cur_prefix) {
        case '+':
        case '-': {
            char *copy = (char *)malloc(llen + 1u);
            if (!copy) return SH_PERSIST_ERR_NOMEM;
            if (llen > 0) memcpy(copy, line, llen);
            copy[llen] = '\0';
            dst->type = (p->cur_prefix == '+') ? SH_RESP_SIMPLE : SH_RESP_ERROR;
            dst->str = copy;
            dst->len = llen;
            *out_done = resp_parser_finish_value(p);
            return SH_PERSIST_OK;
        }
        case ':': {
            int64_t v = 0;
            if (!parse_i64_strict(line, llen, &v)) return SH_PERSIST_ERR_PROTO;
            dst->type = SH_RESP_INT;
            dst->integer = v;
            *out_done = resp_parser_finish_value(p);
            return SH_PERSIST_OK;
        }
        case '$': {
            int64_t blen = 0;
            if (!parse_i64_strict(line, llen, &blen)) return SH_PERSIST_ERR_PROTO;
            if (blen == -1) {
                dst->type = SH_RESP_NIL;
                *out_done = resp_parser_finish_value(p);
                return SH_PERSIST_OK;
            }
            if (blen < 0) return SH_PERSIST_ERR_PROTO;
            if ((uint64_t)blen > SH_REDIS_MAX_BULK_BYTES) return SH_PERSIST_ERR_TOO_LARGE;

            size_t sz = (size_t)blen;
            char *buf = (char *)malloc(sz + 1u);
            if (!buf) return SH_PERSIST_ERR_NOMEM;
            buf[sz] = '\0';
            dst->type = SH_RESP_BULK;
            dst->str = buf;
            dst->len = sz;
            p->bulk_expected = sz;
            p->bulk_received = 0;
            p->state = (sz == 0) ? RESP_ST_BULK_CR : RESP_ST_BULK_DATA;
            return SH_PERSIST_OK;
        }
        case '*': {
            int64_t alen = 0;
            if (!parse_i64_strict(line, llen, &alen)) return SH_PERSIST_ERR_PROTO;
            if (alen == -1) {
                dst->type = SH_RESP_NIL;
                *out_done = resp_parser_finish_value(p);
                return SH_PERSIST_OK;
            }
            if (alen < 0) return SH_PERSIST_ERR_PROTO;
            if ((uint64_t)alen > SH_REDIS_MAX_ARRAY_LEN) return SH_PERSIST_ERR_TOO_LARGE;

            dst->type = SH_RESP_ARRAY;
            dst->count = (size_t)alen;
            if (alen == 0) {
                dst->elems = NULL;
                *out_done = resp_parser_finish_value(p);
                return SH_PERSIST_OK;
            }
            if (p->depth >= SH_REDIS_MAX_DEPTH) return SH_PERSIST_ERR_PROTO;

            ShRespValue *elems = (ShRespValue *)calloc((size_t)alen, sizeof(ShRespValue));
            if (!elems) return SH_PERSIST_ERR_NOMEM;
            dst->elems = elems;
            p->stack[p->depth].arr = dst;
            p->stack[p->depth].index = 0;
            p->stack[p->depth].count = (size_t)alen;
            p->depth++;
            p->state = RESP_ST_TYPE;
            return SH_PERSIST_OK;
        }
        default:
            return SH_PERSIST_ERR_PROTO;
    }
}

SH_API int sh_resp_parser_feed(ShRespParser *p,
                               const uint8_t *data,
                               size_t len,
                               size_t *out_consumed,
                               ShRespValue *out_val) {
    if (!p || !out_val || (len > 0 && !data)) return SH_PERSIST_ERR_INVALID;
    if (out_consumed) *out_consumed = 0;

    size_t pos = 0;
    while (pos < len) {
        switch (p->state) {
            case RESP_ST_TYPE: {
                char c = (char)data[pos++];
                if (c != '+' && c != '-' && c != ':' && c != '$' && c != '*') {
                    sh_resp_parser_reset(p);
                    if (out_consumed) *out_consumed = pos;
                    return SH_PERSIST_ERR_PROTO;
                }
                p->has_root = true;
                p->cur_prefix = c;
                p->line_len = 0;
                p->line_saw_cr = false;
                p->line_buf[0] = '\0';
                p->state = RESP_ST_LINE;
                break;
            }
            case RESP_ST_LINE: {
                char c = (char)data[pos++];
                if (p->line_saw_cr) {
                    if (c != '\n') {
                        sh_resp_parser_reset(p);
                        if (out_consumed) *out_consumed = pos;
                        return SH_PERSIST_ERR_PROTO;
                    }
                    p->line_saw_cr = false;
                    bool done = false;
                    int rc = resp_parser_commit_line(p, &done);
                    if (rc != SH_PERSIST_OK) {
                        sh_resp_parser_reset(p);
                        if (out_consumed) *out_consumed = pos;
                        return rc;
                    }
                    if (done) {
                        *out_val = p->root;
                        memset(&p->root, 0, sizeof(p->root));
                        p->has_root = false;
                        p->depth = 0;
                        p->state = RESP_ST_TYPE;
                        if (out_consumed) *out_consumed = pos;
                        return 1;
                    }
                } else if (c == '\r') {
                    p->line_saw_cr = true;
                } else if (c == '\n') {
                    sh_resp_parser_reset(p);
                    if (out_consumed) *out_consumed = pos;
                    return SH_PERSIST_ERR_PROTO;
                } else {
                    int rc = resp_parser_append_line(p, c);
                    if (rc != SH_PERSIST_OK) {
                        sh_resp_parser_reset(p);
                        if (out_consumed) *out_consumed = pos;
                        return rc;
                    }
                }
                break;
            }
            case RESP_ST_BULK_DATA: {
                ShRespValue *dst = resp_parser_target(p);
                size_t rem_in = len - pos;
                size_t rem_bulk = p->bulk_expected - p->bulk_received;
                size_t take = rem_in < rem_bulk ? rem_in : rem_bulk;
                memcpy(dst->str + p->bulk_received, data + pos, take);
                p->bulk_received += take;
                pos += take;
                if (p->bulk_received == p->bulk_expected) {
                    dst->str[p->bulk_expected] = '\0';
                    p->state = RESP_ST_BULK_CR;
                }
                break;
            }
            case RESP_ST_BULK_CR: {
                if (data[pos++] != '\r') {
                    sh_resp_parser_reset(p);
                    if (out_consumed) *out_consumed = pos;
                    return SH_PERSIST_ERR_PROTO;
                }
                p->state = RESP_ST_BULK_LF;
                break;
            }
            case RESP_ST_BULK_LF: {
                if (data[pos++] != '\n') {
                    sh_resp_parser_reset(p);
                    if (out_consumed) *out_consumed = pos;
                    return SH_PERSIST_ERR_PROTO;
                }
                if (resp_parser_finish_value(p)) {
                    *out_val = p->root;
                    memset(&p->root, 0, sizeof(p->root));
                    p->has_root = false;
                    p->depth = 0;
                    p->state = RESP_ST_TYPE;
                    if (out_consumed) *out_consumed = pos;
                    return 1;
                }
                break;
            }
        }
    }

    if (out_consumed) *out_consumed = pos;
    return 0;
}

/* =========================================================================
 * Zero-Dependency RESP2 TCP Client (ShRedisClient)
 * ========================================================================= */

struct ShRedisClient {
    int           fd;
    uint32_t      timeout_ms;
    ShRespParser *parser;
    uint8_t       rx_buf[SH_REDIS_RX_BUF_CAP];
    size_t        rx_head;
    size_t        rx_len;
    char          last_error[SH_REDIS_ERR_BUF_SIZE];
};

SH_API ShRedisClient *sh_redis_create(uint32_t timeout_ms) {
    ShRedisClient *cli = (ShRedisClient *)calloc(1, sizeof(ShRedisClient));
    if (!cli) return NULL;
    cli->fd = -1;
    cli->timeout_ms = timeout_ms ? timeout_ms : SH_REDIS_DEFAULT_TIMEOUT_MS;
    cli->parser = sh_resp_parser_create();
    if (!cli->parser) {
        free(cli);
        return NULL;
    }
    return cli;
}

SH_API void sh_redis_close(ShRedisClient *cli) {
    if (!cli) return;
    if (cli->fd >= 0) {
        close(cli->fd);
        cli->fd = -1;
    }
    cli->rx_head = 0;
    cli->rx_len = 0;
    sh_resp_parser_reset(cli->parser);
}

SH_API void sh_redis_destroy(ShRedisClient *cli) {
    if (!cli) return;
    sh_redis_close(cli);
    sh_resp_parser_destroy(cli->parser);
    free(cli);
}

SH_API bool sh_redis_is_connected(const ShRedisClient *cli) {
    return cli && cli->fd >= 0;
}

SH_API const char *sh_redis_last_error(const ShRedisClient *cli) {
    return cli ? cli->last_error : "";
}

static void redis_set_error(ShRedisClient *cli, const char *msg) {
    if (!cli) return;
    if (!msg) {
        cli->last_error[0] = '\0';
        return;
    }
    copy_err_msg(cli->last_error, sizeof(cli->last_error), msg, strlen(msg));
}

SH_API int sh_redis_connect(ShRedisClient *cli, const char *host, uint16_t port) {
    if (!cli || !host || host[0] == '\0' || port == 0) return SH_PERSIST_ERR_INVALID;
    sh_redis_close(cli);
    redis_set_error(cli, "");

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo *res = NULL;
    int gai_rc = getaddrinfo(host, port_str, &hints, &res);
    if (gai_rc != 0 || !res) {
        redis_set_error(cli, gai_strerror(gai_rc));
        return SH_PERSIST_ERR_CONNECT;
    }

    int last_err = SH_PERSIST_ERR_CONNECT;
    int64_t deadline = persist_mono_ms() + (int64_t)cli->timeout_ms;

    for (struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next) {
        int fd = socket(ai->ai_family, ai->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, ai->ai_protocol);
        if (fd < 0) continue;

        int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc < 0) {
            if (errno != EINPROGRESS) {
                close(fd);
                continue;
            }
            for (;;) {
                int64_t rem = deadline - persist_mono_ms();
                if (rem <= 0) {
                    last_err = SH_PERSIST_ERR_TIMEOUT;
                    close(fd);
                    fd = -1;
                    break;
                }
                struct pollfd pfd;
                pfd.fd = fd;
                pfd.events = POLLOUT;
                pfd.revents = 0;
                int prc = poll(&pfd, 1, (int)(rem > INT_MAX ? INT_MAX : rem));
                if (prc < 0) {
                    if (errno == EINTR) continue;
                    close(fd);
                    fd = -1;
                    break;
                }
                if (prc == 0) {
                    last_err = SH_PERSIST_ERR_TIMEOUT;
                    close(fd);
                    fd = -1;
                    break;
                }
                int so_err = 0;
                socklen_t slen = sizeof(so_err);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) < 0 || so_err != 0) {
                    close(fd);
                    fd = -1;
                }
                break;
            }
        }

        if (fd >= 0) {
            /* Switch to blocking mode with SO_RCVTIMEO / SO_SNDTIMEO and TCP_NODELAY. */
            int flags = fcntl(fd, F_GETFL, 0);
            if (flags < 0 || fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) < 0) {
                close(fd);
                continue;
            }
            int one = 1;
            (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

            struct timeval tv;
            tv.tv_sec = (time_t)(cli->timeout_ms / 1000u);
            tv.tv_usec = (suseconds_t)((cli->timeout_ms % 1000u) * 1000u);
            (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

            cli->fd = fd;
            freeaddrinfo(res);
            return SH_PERSIST_OK;
        }
    }

    freeaddrinfo(res);
    redis_set_error(cli, last_err == SH_PERSIST_ERR_TIMEOUT ? "connect timeout" : "connect failed");
    return last_err;
}

SH_API int sh_redis_connect_url(ShRedisClient *cli, const char *url) {
    if (!cli || !url) return SH_PERSIST_ERR_INVALID;
    ShRedisUrl parsed;
    int rc = sh_redis_parse_url(url, &parsed);
    if (rc != SH_PERSIST_OK) {
        redis_set_error(cli, "invalid redis url");
        return rc;
    }
    rc = sh_redis_connect(cli, parsed.host, parsed.port);
    if (rc != SH_PERSIST_OK) return rc;

    if (parsed.has_auth) {
        rc = sh_redis_auth(cli, parsed.username[0] ? parsed.username : NULL, parsed.password);
        if (rc != SH_PERSIST_OK) {
            sh_redis_close(cli);
            return rc;
        }
    }
    if (parsed.db > 0) {
        rc = sh_redis_select(cli, parsed.db);
        if (rc != SH_PERSIST_OK) {
            sh_redis_close(cli);
            return rc;
        }
    }
    return SH_PERSIST_OK;
}

static int redis_send_all(ShRedisClient *cli, const uint8_t *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(cli->fd, buf + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            int err = (errno == EAGAIN || errno == EWOULDBLOCK)
                ? SH_PERSIST_ERR_TIMEOUT
                : SH_PERSIST_ERR_IO;
            redis_set_error(cli, strerror(errno));
            sh_redis_close(cli);
            return err;
        }
        if (n == 0) {
            redis_set_error(cli, "socket closed during send");
            sh_redis_close(cli);
            return SH_PERSIST_ERR_IO;
        }
        sent += (size_t)n;
    }
    return SH_PERSIST_OK;
}

static int redis_read_reply(ShRedisClient *cli, ShRespValue *out_reply) {
    sh_resp_parser_reset(cli->parser);
    memset(out_reply, 0, sizeof(*out_reply));

    for (;;) {
        if (cli->rx_head < cli->rx_len) {
            size_t consumed = 0;
            int rc = sh_resp_parser_feed(cli->parser,
                                         cli->rx_buf + cli->rx_head,
                                         cli->rx_len - cli->rx_head,
                                         &consumed,
                                         out_reply);
            cli->rx_head += consumed;
            if (cli->rx_head == cli->rx_len) {
                cli->rx_head = 0;
                cli->rx_len = 0;
            }
            if (rc == 1) {
                if (out_reply->type == SH_RESP_ERROR) {
                    copy_err_msg(cli->last_error, sizeof(cli->last_error),
                                 out_reply->str, out_reply->len);
                }
                return SH_PERSIST_OK;
            }
            if (rc < 0) {
                redis_set_error(cli, sh_persist_err_str(rc));
                sh_redis_close(cli);
                return rc;
            }
        }

        ssize_t n = recv(cli->fd, cli->rx_buf, sizeof(cli->rx_buf), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            int err = (errno == EAGAIN || errno == EWOULDBLOCK)
                ? SH_PERSIST_ERR_TIMEOUT
                : SH_PERSIST_ERR_IO;
            redis_set_error(cli, strerror(errno));
            sh_redis_close(cli);
            return err;
        }
        if (n == 0) {
            redis_set_error(cli, "peer closed connection");
            sh_redis_close(cli);
            return SH_PERSIST_ERR_IO;
        }
        cli->rx_head = 0;
        cli->rx_len = (size_t)n;
    }
}

SH_API int sh_redis_command_argv(ShRedisClient *cli,
                                 size_t argc,
                                 const char *const *argv,
                                 const size_t *argv_len,
                                 ShRespValue *out_reply) {
    if (!cli || !out_reply) return SH_PERSIST_ERR_INVALID;
    if (cli->fd < 0) return SH_PERSIST_ERR_CONNECT;

    uint8_t *wire = NULL;
    size_t wire_len = 0;
    int rc = sh_resp_encode_cmd(argc, argv, argv_len, &wire, &wire_len);
    if (rc != SH_PERSIST_OK) return rc;

    redis_set_error(cli, "");
    rc = redis_send_all(cli, wire, wire_len);
    free(wire);
    if (rc != SH_PERSIST_OK) return rc;

    return redis_read_reply(cli, out_reply);
}

static int redis_expect_ok(ShRedisClient *cli, ShRespValue *reply) {
    if (reply->type == SH_RESP_ERROR) {
        sh_resp_value_free(reply);
        return SH_PERSIST_ERR_REDIS;
    }
    bool ok = (reply->type == SH_RESP_SIMPLE && reply->str &&
               reply->len == 2u && memcmp(reply->str, "OK", 2) == 0);
    sh_resp_value_free(reply);
    if (!ok) {
        redis_set_error(cli, "unexpected non-OK reply");
        return SH_PERSIST_ERR_PROTO;
    }
    return SH_PERSIST_OK;
}

static int redis_expect_int(ShRedisClient *cli, ShRespValue *reply, int64_t *out_int) {
    if (reply->type == SH_RESP_ERROR) {
        sh_resp_value_free(reply);
        return SH_PERSIST_ERR_REDIS;
    }
    if (reply->type != SH_RESP_INT) {
        sh_resp_value_free(reply);
        redis_set_error(cli, "expected integer reply");
        return SH_PERSIST_ERR_PROTO;
    }
    if (out_int) *out_int = reply->integer;
    sh_resp_value_free(reply);
    return SH_PERSIST_OK;
}

static int redis_expect_bulk_or_nil(ShRedisClient *cli,
                                    ShRespValue *reply,
                                    uint8_t **out_val,
                                    size_t *out_len) {
    *out_val = NULL;
    *out_len = 0;
    if (reply->type == SH_RESP_ERROR) {
        sh_resp_value_free(reply);
        return SH_PERSIST_ERR_REDIS;
    }
    if (reply->type == SH_RESP_NIL) {
        sh_resp_value_free(reply);
        return SH_PERSIST_ERR_NOT_FOUND;
    }
    if (reply->type != SH_RESP_BULK) {
        sh_resp_value_free(reply);
        redis_set_error(cli, "expected bulk string reply");
        return SH_PERSIST_ERR_PROTO;
    }
    *out_val = (uint8_t *)reply->str;
    *out_len = reply->len;
    reply->str = NULL;
    reply->len = 0;
    sh_resp_value_free(reply);
    return SH_PERSIST_OK;
}

SH_API int sh_redis_auth(ShRedisClient *cli, const char *username, const char *password) {
    if (!cli || !password || password[0] == '\0') return SH_PERSIST_ERR_INVALID;
    ShRespValue reply;
    int rc;
    if (username && username[0] != '\0') {
        const char *argv[3] = { "AUTH", username, password };
        rc = sh_redis_command_argv(cli, 3, argv, NULL, &reply);
    } else {
        const char *argv[2] = { "AUTH", password };
        rc = sh_redis_command_argv(cli, 2, argv, NULL, &reply);
    }
    if (rc != SH_PERSIST_OK) return rc;
    return redis_expect_ok(cli, &reply);
}

SH_API int sh_redis_select(ShRedisClient *cli, int db) {
    if (!cli || db < 0) return SH_PERSIST_ERR_INVALID;
    char db_str[32];
    snprintf(db_str, sizeof(db_str), "%d", db);
    const char *argv[2] = { "SELECT", db_str };
    ShRespValue reply;
    int rc = sh_redis_command_argv(cli, 2, argv, NULL, &reply);
    if (rc != SH_PERSIST_OK) return rc;
    return redis_expect_ok(cli, &reply);
}

SH_API int sh_redis_ping(ShRedisClient *cli) {
    if (!cli) return SH_PERSIST_ERR_INVALID;
    const char *argv[1] = { "PING" };
    ShRespValue reply;
    int rc = sh_redis_command_argv(cli, 1, argv, NULL, &reply);
    if (rc != SH_PERSIST_OK) return rc;
    if (reply.type == SH_RESP_ERROR) {
        sh_resp_value_free(&reply);
        return SH_PERSIST_ERR_REDIS;
    }
    bool ok = ((reply.type == SH_RESP_SIMPLE || reply.type == SH_RESP_BULK) &&
               reply.str && reply.len == 4u && memcmp(reply.str, "PONG", 4) == 0);
    sh_resp_value_free(&reply);
    if (!ok) {
        redis_set_error(cli, "unexpected PING reply");
        return SH_PERSIST_ERR_PROTO;
    }
    return SH_PERSIST_OK;
}

SH_API int sh_redis_set_px(ShRedisClient *cli,
                           const char *key,
                           const void *val,
                           size_t val_len,
                           int64_t ttl_ms) {
    if (!cli || !key || key[0] == '\0') return SH_PERSIST_ERR_INVALID;
    if (val_len > 0 && !val) return SH_PERSIST_ERR_INVALID;
    if (val_len > SH_REDIS_MAX_BULK_BYTES) return SH_PERSIST_ERR_TOO_LARGE;

    const char *val_ptr = val ? (const char *)val : "";
    ShRespValue reply;
    int rc;
    if (ttl_ms > 0) {
        char ttl_str[32];
        int tlen = snprintf(ttl_str, sizeof(ttl_str), "%" PRId64, ttl_ms);
        const char *argv[5] = { "SET", key, val_ptr, "PX", ttl_str };
        const size_t lens[5] = { 3u, strlen(key), val_len, 2u, (size_t)tlen };
        rc = sh_redis_command_argv(cli, 5, argv, lens, &reply);
    } else {
        const char *argv[3] = { "SET", key, val_ptr };
        const size_t lens[3] = { 3u, strlen(key), val_len };
        rc = sh_redis_command_argv(cli, 3, argv, lens, &reply);
    }
    if (rc != SH_PERSIST_OK) return rc;
    return redis_expect_ok(cli, &reply);
}

SH_API int sh_redis_get(ShRedisClient *cli,
                        const char *key,
                        uint8_t **out_val,
                        size_t *out_len) {
    if (!cli || !key || key[0] == '\0' || !out_val || !out_len) {
        return SH_PERSIST_ERR_INVALID;
    }
    const char *argv[2] = { "GET", key };
    ShRespValue reply;
    int rc = sh_redis_command_argv(cli, 2, argv, NULL, &reply);
    if (rc != SH_PERSIST_OK) return rc;
    return redis_expect_bulk_or_nil(cli, &reply, out_val, out_len);
}

SH_API int sh_redis_del(ShRedisClient *cli, const char *key, int64_t *out_deleted) {
    if (!cli || !key || key[0] == '\0') return SH_PERSIST_ERR_INVALID;
    const char *argv[2] = { "DEL", key };
    ShRespValue reply;
    int rc = sh_redis_command_argv(cli, 2, argv, NULL, &reply);
    if (rc != SH_PERSIST_OK) return rc;
    return redis_expect_int(cli, &reply, out_deleted);
}

SH_API int sh_redis_hset(ShRedisClient *cli,
                         const char *key,
                         const char *field,
                         const void *val,
                         size_t val_len,
                         int64_t *out_added) {
    if (!cli || !key || key[0] == '\0' || !field || field[0] == '\0') {
        return SH_PERSIST_ERR_INVALID;
    }
    if (val_len > 0 && !val) return SH_PERSIST_ERR_INVALID;
    if (val_len > SH_REDIS_MAX_BULK_BYTES) return SH_PERSIST_ERR_TOO_LARGE;

    const char *val_ptr = val ? (const char *)val : "";
    const char *argv[4] = { "HSET", key, field, val_ptr };
    const size_t lens[4] = { 4u, strlen(key), strlen(field), val_len };
    ShRespValue reply;
    int rc = sh_redis_command_argv(cli, 4, argv, lens, &reply);
    if (rc != SH_PERSIST_OK) return rc;
    return redis_expect_int(cli, &reply, out_added);
}

SH_API int sh_redis_hget(ShRedisClient *cli,
                         const char *key,
                         const char *field,
                         uint8_t **out_val,
                         size_t *out_len) {
    if (!cli || !key || key[0] == '\0' || !field || field[0] == '\0' || !out_val || !out_len) {
        return SH_PERSIST_ERR_INVALID;
    }
    const char *argv[3] = { "HGET", key, field };
    ShRespValue reply;
    int rc = sh_redis_command_argv(cli, 3, argv, NULL, &reply);
    if (rc != SH_PERSIST_OK) return rc;
    return redis_expect_bulk_or_nil(cli, &reply, out_val, out_len);
}

SH_API int sh_redis_hgetall(ShRedisClient *cli,
                            const char *key,
                            ShPersistKv **out_items,
                            size_t *out_count) {
    if (!cli || !key || key[0] == '\0' || !out_items || !out_count) {
        return SH_PERSIST_ERR_INVALID;
    }
    *out_items = NULL;
    *out_count = 0;

    const char *argv[2] = { "HGETALL", key };
    ShRespValue reply;
    int rc = sh_redis_command_argv(cli, 2, argv, NULL, &reply);
    if (rc != SH_PERSIST_OK) return rc;

    if (reply.type == SH_RESP_ERROR) {
        sh_resp_value_free(&reply);
        return SH_PERSIST_ERR_REDIS;
    }
    if (reply.type == SH_RESP_NIL) {
        sh_resp_value_free(&reply);
        return SH_PERSIST_OK;
    }
    if (reply.type != SH_RESP_ARRAY || (reply.count % 2u) != 0) {
        sh_resp_value_free(&reply);
        redis_set_error(cli, "expected even-length array from HGETALL");
        return SH_PERSIST_ERR_PROTO;
    }
    if (reply.count == 0) {
        sh_resp_value_free(&reply);
        return SH_PERSIST_OK;
    }

    size_t n = reply.count / 2u;
    ShPersistKv *items = (ShPersistKv *)calloc(n, sizeof(ShPersistKv));
    if (!items) {
        sh_resp_value_free(&reply);
        return SH_PERSIST_ERR_NOMEM;
    }

    for (size_t i = 0; i < n; i++) {
        ShRespValue *k = &reply.elems[i * 2u];
        ShRespValue *v = &reply.elems[i * 2u + 1u];
        if ((k->type != SH_RESP_BULK && k->type != SH_RESP_SIMPLE) ||
            (v->type != SH_RESP_BULK && v->type != SH_RESP_SIMPLE)) {
            sh_persist_kv_list_free(items, n);
            sh_resp_value_free(&reply);
            redis_set_error(cli, "unexpected element type in HGETALL");
            return SH_PERSIST_ERR_PROTO;
        }
        items[i].key = k->str;
        items[i].key_len = k->len;
        k->str = NULL;
        k->len = 0;

        items[i].val = (uint8_t *)v->str;
        items[i].val_len = v->len;
        v->str = NULL;
        v->len = 0;
    }

    sh_resp_value_free(&reply);
    *out_items = items;
    *out_count = n;
    return SH_PERSIST_OK;
}

SH_API int sh_redis_hdel(ShRedisClient *cli,
                         const char *key,
                         const char *field,
                         int64_t *out_deleted) {
    if (!cli || !key || key[0] == '\0' || !field || field[0] == '\0') {
        return SH_PERSIST_ERR_INVALID;
    }
    const char *argv[3] = { "HDEL", key, field };
    ShRespValue reply;
    int rc = sh_redis_command_argv(cli, 3, argv, NULL, &reply);
    if (rc != SH_PERSIST_OK) return rc;
    return redis_expect_int(cli, &reply, out_deleted);
}

SH_API int sh_redis_pexpire(ShRedisClient *cli,
                            const char *key,
                            int64_t ttl_ms,
                            bool *out_applied) {
    if (!cli || !key || key[0] == '\0' || ttl_ms <= 0) {
        return SH_PERSIST_ERR_INVALID;
    }
    char ttl_str[32];
    snprintf(ttl_str, sizeof(ttl_str), "%" PRId64, ttl_ms);
    const char *argv[3] = { "PEXPIRE", key, ttl_str };
    ShRespValue reply;
    int rc = sh_redis_command_argv(cli, 3, argv, NULL, &reply);
    if (rc != SH_PERSIST_OK) return rc;
    int64_t applied = 0;
    rc = redis_expect_int(cli, &reply, &applied);
    if (rc == SH_PERSIST_OK && out_applied) {
        *out_applied = (applied != 0);
    }
    return rc;
}

/* =========================================================================
 * Atomic Local Disk Helpers
 * ========================================================================= */

static int mkdir_p(const char *path, mode_t mode) {
    if (!path || path[0] == '\0') return SH_PERSIST_ERR_INVALID;
    char buf[SH_PERSIST_PATH_MAX];
    size_t len = strlen(path);
    if (len >= sizeof(buf)) return SH_PERSIST_ERR_INVALID;
    memcpy(buf, path, len + 1u);

    while (len > 1u && buf[len - 1u] == '/') {
        buf[--len] = '\0';
    }

    for (size_t i = 1u; i < len; i++) {
        if (buf[i] == '/') {
            buf[i] = '\0';
            if (mkdir(buf, mode) < 0 && errno != EEXIST) {
                return SH_PERSIST_ERR_IO;
            }
            buf[i] = '/';
        }
    }
    if (mkdir(buf, mode) < 0 && errno != EEXIST) {
        return SH_PERSIST_ERR_IO;
    }
    struct stat st;
    if (stat(buf, &st) < 0 || !S_ISDIR(st.st_mode)) {
        return SH_PERSIST_ERR_IO;
    }
    return SH_PERSIST_OK;
}

static bool encode_safe_filename(const char *id, char *out, size_t out_cap) {
    if (!id || id[0] == '\0') return false;
    static const char hex[] = "0123456789ABCDEF";
    size_t len = strlen(id);
    if (len > SH_PERSIST_ID_MAX) return false;

    size_t pos = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)id[i];
        bool safe = ((c >= 'A' && c <= 'Z') ||
                     (c >= 'a' && c <= 'z') ||
                     (c >= '0' && c <= '9') ||
                     c == '-' || c == '_');
        if (safe) {
            if (pos + 1u >= out_cap) return false;
            out[pos++] = (char)c;
        } else {
            if (pos + 3u >= out_cap) return false;
            out[pos++] = '%';
            out[pos++] = hex[(c >> 4) & 0x0Fu];
            out[pos++] = hex[c & 0x0Fu];
        }
    }
    out[pos] = '\0';
    return true;
}

static bool decode_safe_filename(const char *name, size_t name_len, char **out_id, size_t *out_len) {
    char *buf = (char *)malloc(name_len + 1u);
    if (!buf) return false;
    size_t pos = 0;
    for (size_t i = 0; i < name_len; i++) {
        char c = name[i];
        if (c == '%') {
            if (i + 2u >= name_len) {
                free(buf);
                return false;
            }
            int hi = hex_val(name[i + 1u]);
            int lo = hex_val(name[i + 2u]);
            if (hi < 0 || lo < 0) {
                free(buf);
                return false;
            }
            c = (char)((hi << 4) | lo);
            i += 2u;
        }
        buf[pos++] = c;
    }
    buf[pos] = '\0';
    *out_id = buf;
    *out_len = pos;
    return true;
}

static void fsync_parent_dir(const char *filepath) {
    const char *slash = strrchr(filepath, '/');
    if (!slash) return;
    char dir[SH_PERSIST_PATH_MAX];
    size_t dlen = (slash == filepath) ? 1u : (size_t)(slash - filepath);
    if (dlen >= sizeof(dir)) return;
    memcpy(dir, filepath, dlen);
    dir[dlen] = '\0';
    int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd >= 0) {
        (void)fsync(dfd);
        close(dfd);
    }
}

/* Crash-safe atomic write: write to <path>.tmp.<pid>, fsync(), close(), rename(), fsync(dir). */
static int atomic_write_file(const char *path, const void *data, size_t len) {
    if (!path || (len > 0 && !data)) return SH_PERSIST_ERR_INVALID;

    char tmp_path[SH_PERSIST_PATH_MAX + 64u];
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%ld", path, (long)getpid());
    if (n <= 0 || (size_t)n >= sizeof(tmp_path)) return SH_PERSIST_ERR_INVALID;

    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return SH_PERSIST_ERR_IO;

    const uint8_t *ptr = (const uint8_t *)data;
    size_t written = 0;
    while (written < len) {
        ssize_t w = write(fd, ptr + written, len - written);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            (void)unlink(tmp_path);
            return SH_PERSIST_ERR_IO;
        }
        written += (size_t)w;
    }

    if (fsync(fd) < 0) {
        close(fd);
        (void)unlink(tmp_path);
        return SH_PERSIST_ERR_IO;
    }
    if (close(fd) < 0) {
        (void)unlink(tmp_path);
        return SH_PERSIST_ERR_IO;
    }
    if (rename(tmp_path, path) < 0) {
        (void)unlink(tmp_path);
        return SH_PERSIST_ERR_IO;
    }

    fsync_parent_dir(path);
    return SH_PERSIST_OK;
}

static int read_entire_file(const char *path, uint8_t **out_data, size_t *out_len) {
    *out_data = NULL;
    *out_len = 0;

    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return (errno == ENOENT) ? SH_PERSIST_ERR_NOT_FOUND : SH_PERSIST_ERR_IO;
    }

    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return SH_PERSIST_ERR_IO;
    }
    if (st.st_size < 0 || (uint64_t)st.st_size > SH_PERSIST_MAX_CHECKPOINT_BYTES) {
        close(fd);
        return SH_PERSIST_ERR_TOO_LARGE;
    }

    size_t sz = (size_t)st.st_size;
    uint8_t *buf = (uint8_t *)malloc(sz + 1u);
    if (!buf) {
        close(fd);
        return SH_PERSIST_ERR_NOMEM;
    }

    size_t got = 0;
    while (got < sz) {
        ssize_t r = read(fd, buf + got, sz - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            free(buf);
            close(fd);
            return SH_PERSIST_ERR_IO;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);

    buf[got] = '\0';
    *out_data = buf;
    *out_len = got;
    return SH_PERSIST_OK;
}

static int unlink_idempotent(const char *path) {
    if (unlink(path) < 0) {
        if (errno == ENOENT) return SH_PERSIST_OK;
        return SH_PERSIST_ERR_IO;
    }
    fsync_parent_dir(path);
    return SH_PERSIST_OK;
}

static int disk_load_dir_json(const char *dir_path, ShPersistKv **out_items, size_t *out_count) {
    *out_items = NULL;
    *out_count = 0;

    DIR *d = opendir(dir_path);
    if (!d) {
        if (errno == ENOENT) return SH_PERSIST_OK;
        return SH_PERSIST_ERR_IO;
    }

    ShPersistKv *items = NULL;
    size_t count = 0;
    size_t cap = 0;
    int err = SH_PERSIST_OK;

    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        const char *name = de->d_name;
        if (name[0] == '.') continue;

        size_t nlen = strlen(name);
        if (nlen <= 5u || memcmp(name + nlen - 5u, ".json", 5) != 0) {
            continue; /* Ignores .tmp.<pid> files and non-json entries */
        }

        char full_path[SH_PERSIST_PATH_MAX + 300u];
        int pn = snprintf(full_path, sizeof(full_path), "%s/%s", dir_path, name);
        if (pn <= 0 || (size_t)pn >= sizeof(full_path)) continue;

        char *key = NULL;
        size_t key_len = 0;
        if (!decode_safe_filename(name, nlen - 5u, &key, &key_len)) continue;

        uint8_t *val = NULL;
        size_t val_len = 0;
        int rc = read_entire_file(full_path, &val, &val_len);
        if (rc == SH_PERSIST_ERR_NOT_FOUND) {
            free(key);
            continue;
        }
        if (rc != SH_PERSIST_OK) {
            free(key);
            err = rc;
            break;
        }

        if (count == cap) {
            size_t new_cap = cap ? (cap * 2u) : 16u;
            ShPersistKv *ni = (ShPersistKv *)realloc(items, new_cap * sizeof(ShPersistKv));
            if (!ni) {
                free(key);
                free(val);
                err = SH_PERSIST_ERR_NOMEM;
                break;
            }
            items = ni;
            cap = new_cap;
        }

        items[count].key = key;
        items[count].key_len = key_len;
        items[count].val = val;
        items[count].val_len = val_len;
        count++;
    }

    closedir(d);

    if (err != SH_PERSIST_OK) {
        sh_persist_kv_list_free(items, count);
        return err;
    }

    *out_items = items;
    *out_count = count;
    return SH_PERSIST_OK;
}

/* =========================================================================
 * Stronghold Protocol Persistence Layer (ShPersister)
 * ========================================================================= */

struct ShPersister {
    pthread_mutex_t  lock;
    bool             has_redis;
    bool             has_disk;
    bool             fallback_to_disk;
    char             redis_url[SH_PERSIST_URL_MAX];
    char             disk_dir[SH_PERSIST_PATH_MAX];
    char             prefix[SH_PERSIST_PREFIX_MAX];
    int64_t          ttl_ms;
    uint32_t         timeout_ms;
    ShRedisClient   *redis;
    ShPersistBackend active_backend;
    char             last_error[SH_REDIS_ERR_BUF_SIZE];
};

static void persister_set_error(ShPersister *p, const char *msg) {
    if (!p) return;
    if (!msg) {
        p->last_error[0] = '\0';
        return;
    }
    copy_err_msg(p->last_error, sizeof(p->last_error), msg, strlen(msg));
}

static bool persister_is_transient_redis_err(int rc) {
    return rc == SH_PERSIST_ERR_CONNECT ||
           rc == SH_PERSIST_ERR_IO ||
           rc == SH_PERSIST_ERR_TIMEOUT;
}

static int persister_ensure_redis(ShPersister *p) {
    if (!p->has_redis || !p->redis) return SH_PERSIST_ERR_UNCONFIGURED;
    if (sh_redis_is_connected(p->redis)) return SH_PERSIST_OK;
    int rc = sh_redis_connect_url(p->redis, p->redis_url);
    if (rc != SH_PERSIST_OK) {
        persister_set_error(p, sh_redis_last_error(p->redis));
    }
    return rc;
}

static int persister_build_key(const ShPersister *p,
                               const char *suffix,
                               const char *id,
                               char *out,
                               size_t out_cap) {
    int n;
    if (id) {
        n = snprintf(out, out_cap, "%s%s%s", p->prefix, suffix, id);
    } else {
        n = snprintf(out, out_cap, "%s%s", p->prefix, suffix);
    }
    if (n <= 0 || (size_t)n >= out_cap) return SH_PERSIST_ERR_INVALID;
    return SH_PERSIST_OK;
}

static int persister_build_disk_path(const ShPersister *p,
                                     const char *subdir,
                                     const char *id,
                                     const char *ext,
                                     char *out,
                                     size_t out_cap) {
    if (!subdir && !id) {
        int n = snprintf(out, out_cap, "%s/%s", p->disk_dir, ext);
        return (n > 0 && (size_t)n < out_cap) ? SH_PERSIST_OK : SH_PERSIST_ERR_INVALID;
    }
    char safe[SH_PERSIST_ID_MAX * 3u + 1u];
    if (!encode_safe_filename(id, safe, sizeof(safe))) return SH_PERSIST_ERR_INVALID;
    int n = snprintf(out, out_cap, "%s/%s/%s%s", p->disk_dir, subdir, safe, ext);
    return (n > 0 && (size_t)n < out_cap) ? SH_PERSIST_OK : SH_PERSIST_ERR_INVALID;
}

static int persister_init_disk_dirs(const char *disk_dir) {
    int rc = mkdir_p(disk_dir, 0700);
    if (rc != SH_PERSIST_OK) return rc;

    static const char *const subdirs[3] = { "sessions", "rooms", "cp" };
    char sub[SH_PERSIST_PATH_MAX + 32u];
    for (size_t i = 0; i < 3u; i++) {
        int n = snprintf(sub, sizeof(sub), "%s/%s", disk_dir, subdirs[i]);
        if (n <= 0 || (size_t)n >= sizeof(sub)) return SH_PERSIST_ERR_INVALID;
        rc = mkdir_p(sub, 0700);
        if (rc != SH_PERSIST_OK) return rc;
    }
    return SH_PERSIST_OK;
}

static int format_lobby_head_json(const char *kind,
                                  int64_t saved_at_ms,
                                  char *out,
                                  size_t out_cap,
                                  size_t *out_len) {
    const char *k = (kind && kind[0] != '\0') ? kind : "local";
    if (saved_at_ms <= 0) saved_at_ms = persist_now_ms();

    /* JSON-escape kind string safely. */
    char escaped[128];
    size_t ep = 0;
    for (const char *c = k; *c; c++) {
        unsigned char uc = (unsigned char)*c;
        if (uc < 0x20u) return SH_PERSIST_ERR_INVALID;
        if (uc == '"' || uc == '\\') {
            if (ep + 2u >= sizeof(escaped)) return SH_PERSIST_ERR_INVALID;
            escaped[ep++] = '\\';
            escaped[ep++] = (char)uc;
        } else {
            if (ep + 1u >= sizeof(escaped)) return SH_PERSIST_ERR_INVALID;
            escaped[ep++] = (char)uc;
        }
    }
    escaped[ep] = '\0';

    int n = snprintf(out, out_cap,
                     "{\"v\":1,\"kind\":\"%s\",\"savedAt\":%" PRId64 "}",
                     escaped, saved_at_ms);
    if (n <= 0 || (size_t)n >= out_cap) return SH_PERSIST_ERR_INVALID;
    *out_len = (size_t)n;
    return SH_PERSIST_OK;
}

SH_API void sh_persister_config_default(ShPersisterConfig *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->prefix = SH_PERSIST_DEFAULT_PREFIX;
    cfg->ttl_ms = SH_PERSIST_TTL_MS;
    cfg->timeout_ms = SH_REDIS_DEFAULT_TIMEOUT_MS;
    cfg->fallback_to_disk = true;
}

SH_API ShPersister *sh_persister_create(const ShPersisterConfig *cfg) {
    if (!cfg) return NULL;
    bool has_redis = (cfg->redis_url && cfg->redis_url[0] != '\0');
    bool has_disk = (cfg->disk_dir && cfg->disk_dir[0] != '\0');
    if (!has_redis && !has_disk) return NULL;

    if (has_redis) {
        if (strlen(cfg->redis_url) >= SH_PERSIST_URL_MAX) return NULL;
        ShRedisUrl probe;
        if (sh_redis_parse_url(cfg->redis_url, &probe) != SH_PERSIST_OK) {
            return NULL;
        }
    }
    if (has_disk) {
        if (strlen(cfg->disk_dir) >= SH_PERSIST_PATH_MAX - 64u) return NULL;
        if (persister_init_disk_dirs(cfg->disk_dir) != SH_PERSIST_OK) {
            return NULL;
        }
    }

    const char *prefix = (cfg->prefix && cfg->prefix[0] != '\0')
        ? cfg->prefix
        : SH_PERSIST_DEFAULT_PREFIX;
    if (strlen(prefix) >= SH_PERSIST_PREFIX_MAX) return NULL;

    ShPersister *p = (ShPersister *)calloc(1, sizeof(ShPersister));
    if (!p) return NULL;
    pthread_mutex_init(&p->lock, NULL);

    p->has_redis = has_redis;
    p->has_disk = has_disk;
    p->fallback_to_disk = cfg->fallback_to_disk;
    p->ttl_ms = (cfg->ttl_ms > 0) ? cfg->ttl_ms : SH_PERSIST_TTL_MS;
    p->timeout_ms = (cfg->timeout_ms > 0) ? cfg->timeout_ms : SH_REDIS_DEFAULT_TIMEOUT_MS;
    memcpy(p->prefix, prefix, strlen(prefix) + 1u);

    if (has_disk) {
        size_t dlen = strlen(cfg->disk_dir);
        while (dlen > 1u && cfg->disk_dir[dlen - 1u] == '/') dlen--;
        memcpy(p->disk_dir, cfg->disk_dir, dlen);
        p->disk_dir[dlen] = '\0';
    }

    if (has_redis) {
        memcpy(p->redis_url, cfg->redis_url, strlen(cfg->redis_url) + 1u);
        p->redis = sh_redis_create(p->timeout_ms);
        if (!p->redis) {
            pthread_mutex_destroy(&p->lock);
            free(p);
            return NULL;
        }
        int rc = sh_redis_connect_url(p->redis, p->redis_url);
        if (rc == SH_PERSIST_OK) {
            p->active_backend = SH_PERSIST_BACKEND_REDIS;
        } else {
            persister_set_error(p, sh_redis_last_error(p->redis));
            p->active_backend = (has_disk && p->fallback_to_disk)
                ? SH_PERSIST_BACKEND_DISK
                : SH_PERSIST_BACKEND_REDIS;
        }
    } else {
        p->active_backend = SH_PERSIST_BACKEND_DISK;
    }

    return p;
}

SH_API void sh_persister_destroy(ShPersister *p) {
    if (!p) return;
    sh_redis_destroy(p->redis);
    pthread_mutex_destroy(&p->lock);
    free(p);
}

SH_API ShPersistBackend sh_persister_backend(const ShPersister *p) {
    return p ? p->active_backend : SH_PERSIST_BACKEND_NONE;
}

SH_API bool sh_persister_is_redis_connected(const ShPersister *p) {
    return p && p->redis && sh_redis_is_connected(p->redis);
}

SH_API const char *sh_persister_last_error(const ShPersister *p) {
    return p ? p->last_error : "";
}

SH_API int sh_persister_ping(ShPersister *p) {
    if (!p) return SH_PERSIST_ERR_INVALID;
    pthread_mutex_lock(&p->lock);
    int rc = SH_PERSIST_OK;
    if (p->has_redis) {
        rc = persister_ensure_redis(p);
        if (rc == SH_PERSIST_OK) {
            rc = sh_redis_ping(p->redis);
            if (persister_is_transient_redis_err(rc)) {
                if (persister_ensure_redis(p) == SH_PERSIST_OK) {
                    rc = sh_redis_ping(p->redis);
                }
            }
        }
        if (rc == SH_PERSIST_OK) {
            p->active_backend = SH_PERSIST_BACKEND_REDIS;
        } else {
            persister_set_error(p, sh_redis_last_error(p->redis));
            if (p->has_disk && p->fallback_to_disk) {
                p->active_backend = SH_PERSIST_BACKEND_DISK;
                rc = SH_PERSIST_OK;
            }
        }
    } else if (p->has_disk) {
        struct stat st;
        rc = (stat(p->disk_dir, &st) == 0 && S_ISDIR(st.st_mode))
            ? SH_PERSIST_OK
            : SH_PERSIST_ERR_IO;
    } else {
        rc = SH_PERSIST_ERR_UNCONFIGURED;
    }
    pthread_mutex_unlock(&p->lock);
    return rc;
}

/* --- Lobby Head: <prefix>lobby --- */

SH_API int sh_persister_save_lobby_head(ShPersister *p, const char *kind, int64_t saved_at_ms) {
    if (!p) return SH_PERSIST_ERR_INVALID;
    char json[256];
    size_t json_len = 0;
    int rc = format_lobby_head_json(kind, saved_at_ms, json, sizeof(json), &json_len);
    if (rc != SH_PERSIST_OK) return rc;

    pthread_mutex_lock(&p->lock);

    if (p->has_redis) {
        char key[SH_PERSIST_KEY_MAX];
        rc = persister_build_key(p, "lobby", NULL, key, sizeof(key));
        if (rc == SH_PERSIST_OK) {
            rc = persister_ensure_redis(p);
            if (rc == SH_PERSIST_OK) {
                rc = sh_redis_set_px(p->redis, key, json, json_len, p->ttl_ms);
                if (persister_is_transient_redis_err(rc) &&
                    persister_ensure_redis(p) == SH_PERSIST_OK) {
                    rc = sh_redis_set_px(p->redis, key, json, json_len, p->ttl_ms);
                }
            }
        }
        if (rc == SH_PERSIST_OK) {
            p->active_backend = SH_PERSIST_BACKEND_REDIS;
            pthread_mutex_unlock(&p->lock);
            return SH_PERSIST_OK;
        }
        persister_set_error(p, sh_redis_last_error(p->redis));
        if (!p->has_disk || !p->fallback_to_disk) {
            pthread_mutex_unlock(&p->lock);
            return rc;
        }
    }

    char path[SH_PERSIST_PATH_MAX + 64u];
    rc = persister_build_disk_path(p, NULL, NULL, "lobby.json", path, sizeof(path));
    if (rc == SH_PERSIST_OK) {
        rc = atomic_write_file(path, json, json_len);
        if (rc == SH_PERSIST_OK) p->active_backend = SH_PERSIST_BACKEND_DISK;
    }

    pthread_mutex_unlock(&p->lock);
    return rc;
}

SH_API int sh_persister_load_lobby_head(ShPersister *p, char **out_json, size_t *out_len) {
    if (!p || !out_json || !out_len) return SH_PERSIST_ERR_INVALID;
    *out_json = NULL;
    *out_len = 0;

    pthread_mutex_lock(&p->lock);
    int rc = SH_PERSIST_ERR_UNCONFIGURED;

    if (p->has_redis) {
        char key[SH_PERSIST_KEY_MAX];
        rc = persister_build_key(p, "lobby", NULL, key, sizeof(key));
        if (rc == SH_PERSIST_OK) {
            uint8_t *raw = NULL;
            size_t rlen = 0;
            rc = persister_ensure_redis(p);
            if (rc == SH_PERSIST_OK) {
                rc = sh_redis_get(p->redis, key, &raw, &rlen);
                if (persister_is_transient_redis_err(rc) &&
                    persister_ensure_redis(p) == SH_PERSIST_OK) {
                    rc = sh_redis_get(p->redis, key, &raw, &rlen);
                }
            }
            if (rc == SH_PERSIST_OK) {
                *out_json = (char *)raw;
                *out_len = rlen;
                p->active_backend = SH_PERSIST_BACKEND_REDIS;
                pthread_mutex_unlock(&p->lock);
                return SH_PERSIST_OK;
            }
            if (rc == SH_PERSIST_ERR_NOT_FOUND) {
                p->active_backend = SH_PERSIST_BACKEND_REDIS;
                pthread_mutex_unlock(&p->lock);
                return SH_PERSIST_ERR_NOT_FOUND;
            }
        }
        persister_set_error(p, sh_redis_last_error(p->redis));
        if (!p->has_disk || !p->fallback_to_disk) {
            pthread_mutex_unlock(&p->lock);
            return rc;
        }
    }

    char path[SH_PERSIST_PATH_MAX + 64u];
    rc = persister_build_disk_path(p, NULL, NULL, "lobby.json", path, sizeof(path));
    if (rc == SH_PERSIST_OK) {
        uint8_t *raw = NULL;
        size_t rlen = 0;
        rc = read_entire_file(path, &raw, &rlen);
        if (rc == SH_PERSIST_OK) {
            *out_json = (char *)raw;
            *out_len = rlen;
            p->active_backend = SH_PERSIST_BACKEND_DISK;
        }
    }

    pthread_mutex_unlock(&p->lock);
    return rc;
}

/* --- Generic Hash Collection Helpers (Sessions & Rooms) --- */

static int persister_save_hash_item(ShPersister *p,
                                    const char *redis_suffix,
                                    const char *disk_subdir,
                                    const char *id,
                                    const char *json,
                                    size_t json_len) {
    if (!p || !id || id[0] == '\0' || !json) return SH_PERSIST_ERR_INVALID;
    if (json_len > SH_PERSIST_MAX_CHECKPOINT_BYTES) return SH_PERSIST_ERR_TOO_LARGE;

    pthread_mutex_lock(&p->lock);
    int rc = SH_PERSIST_ERR_UNCONFIGURED;

    if (p->has_redis) {
        char key[SH_PERSIST_KEY_MAX];
        rc = persister_build_key(p, redis_suffix, NULL, key, sizeof(key));
        if (rc == SH_PERSIST_OK) {
            rc = persister_ensure_redis(p);
            if (rc == SH_PERSIST_OK) {
                rc = sh_redis_hset(p->redis, key, id, json, json_len, NULL);
                if (persister_is_transient_redis_err(rc) &&
                    persister_ensure_redis(p) == SH_PERSIST_OK) {
                    rc = sh_redis_hset(p->redis, key, id, json, json_len, NULL);
                }
                if (rc == SH_PERSIST_OK) {
                    rc = sh_redis_pexpire(p->redis, key, p->ttl_ms, NULL);
                }
            }
        }
        if (rc == SH_PERSIST_OK) {
            p->active_backend = SH_PERSIST_BACKEND_REDIS;
            pthread_mutex_unlock(&p->lock);
            return SH_PERSIST_OK;
        }
        persister_set_error(p, sh_redis_last_error(p->redis));
        if (!p->has_disk || !p->fallback_to_disk) {
            pthread_mutex_unlock(&p->lock);
            return rc;
        }
    }

    char path[SH_PERSIST_PATH_MAX + 300u];
    rc = persister_build_disk_path(p, disk_subdir, id, ".json", path, sizeof(path));
    if (rc == SH_PERSIST_OK) {
        rc = atomic_write_file(path, json, json_len);
        if (rc == SH_PERSIST_OK) p->active_backend = SH_PERSIST_BACKEND_DISK;
    }

    pthread_mutex_unlock(&p->lock);
    return rc;
}

static int persister_del_hash_item(ShPersister *p,
                                   const char *redis_suffix,
                                   const char *disk_subdir,
                                   const char *id) {
    if (!p || !id || id[0] == '\0') return SH_PERSIST_ERR_INVALID;

    pthread_mutex_lock(&p->lock);
    int rc = SH_PERSIST_ERR_UNCONFIGURED;

    if (p->has_redis) {
        char key[SH_PERSIST_KEY_MAX];
        rc = persister_build_key(p, redis_suffix, NULL, key, sizeof(key));
        if (rc == SH_PERSIST_OK) {
            rc = persister_ensure_redis(p);
            if (rc == SH_PERSIST_OK) {
                rc = sh_redis_hdel(p->redis, key, id, NULL);
                if (persister_is_transient_redis_err(rc) &&
                    persister_ensure_redis(p) == SH_PERSIST_OK) {
                    rc = sh_redis_hdel(p->redis, key, id, NULL);
                }
            }
        }
        if (rc == SH_PERSIST_OK) {
            p->active_backend = SH_PERSIST_BACKEND_REDIS;
            pthread_mutex_unlock(&p->lock);
            return SH_PERSIST_OK;
        }
        persister_set_error(p, sh_redis_last_error(p->redis));
        if (!p->has_disk || !p->fallback_to_disk) {
            pthread_mutex_unlock(&p->lock);
            return rc;
        }
    }

    char path[SH_PERSIST_PATH_MAX + 300u];
    rc = persister_build_disk_path(p, disk_subdir, id, ".json", path, sizeof(path));
    if (rc == SH_PERSIST_OK) {
        rc = unlink_idempotent(path);
        if (rc == SH_PERSIST_OK) p->active_backend = SH_PERSIST_BACKEND_DISK;
    }

    pthread_mutex_unlock(&p->lock);
    return rc;
}

static int persister_load_all_hash(ShPersister *p,
                                   const char *redis_suffix,
                                   const char *disk_subdir,
                                   ShPersistKv **out_items,
                                   size_t *out_count) {
    if (!p || !out_items || !out_count) return SH_PERSIST_ERR_INVALID;
    *out_items = NULL;
    *out_count = 0;

    pthread_mutex_lock(&p->lock);
    int rc = SH_PERSIST_ERR_UNCONFIGURED;

    if (p->has_redis) {
        char key[SH_PERSIST_KEY_MAX];
        rc = persister_build_key(p, redis_suffix, NULL, key, sizeof(key));
        if (rc == SH_PERSIST_OK) {
            rc = persister_ensure_redis(p);
            if (rc == SH_PERSIST_OK) {
                rc = sh_redis_hgetall(p->redis, key, out_items, out_count);
                if (persister_is_transient_redis_err(rc) &&
                    persister_ensure_redis(p) == SH_PERSIST_OK) {
                    rc = sh_redis_hgetall(p->redis, key, out_items, out_count);
                }
            }
        }
        if (rc == SH_PERSIST_OK) {
            p->active_backend = SH_PERSIST_BACKEND_REDIS;
            pthread_mutex_unlock(&p->lock);
            return SH_PERSIST_OK;
        }
        persister_set_error(p, sh_redis_last_error(p->redis));
        if (!p->has_disk || !p->fallback_to_disk) {
            pthread_mutex_unlock(&p->lock);
            return rc;
        }
    }

    char dir_path[SH_PERSIST_PATH_MAX + 64u];
    int n = snprintf(dir_path, sizeof(dir_path), "%s/%s", p->disk_dir, disk_subdir);
    if (n <= 0 || (size_t)n >= sizeof(dir_path)) {
        pthread_mutex_unlock(&p->lock);
        return SH_PERSIST_ERR_INVALID;
    }
    rc = disk_load_dir_json(dir_path, out_items, out_count);
    if (rc == SH_PERSIST_OK) p->active_backend = SH_PERSIST_BACKEND_DISK;

    pthread_mutex_unlock(&p->lock);
    return rc;
}

/* --- Sessions (<prefix>lobby:sessions) --- */

SH_API int sh_persister_save_session(ShPersister *p,
                                     const char *player_id,
                                     const char *json,
                                     size_t json_len) {
    return persister_save_hash_item(p, "lobby:sessions", "sessions", player_id, json, json_len);
}

SH_API int sh_persister_del_session(ShPersister *p, const char *player_id) {
    return persister_del_hash_item(p, "lobby:sessions", "sessions", player_id);
}

SH_API int sh_persister_load_all_sessions(ShPersister *p,
                                          ShPersistKv **out_items,
                                          size_t *out_count) {
    return persister_load_all_hash(p, "lobby:sessions", "sessions", out_items, out_count);
}

/* --- Rooms (<prefix>lobby:rooms) --- */

SH_API int sh_persister_save_room(ShPersister *p,
                                  const char *room_code,
                                  const char *json,
                                  size_t json_len) {
    return persister_save_hash_item(p, "lobby:rooms", "rooms", room_code, json, json_len);
}

SH_API int sh_persister_del_room(ShPersister *p, const char *room_code) {
    return persister_del_hash_item(p, "lobby:rooms", "rooms", room_code);
}

SH_API int sh_persister_load_all_rooms(ShPersister *p,
                                       ShPersistKv **out_items,
                                       size_t *out_count) {
    return persister_load_all_hash(p, "lobby:rooms", "rooms", out_items, out_count);
}

/* --- Match Checkpoints (<prefix>cp:<id>) --- */

SH_API int sh_persister_save_checkpoint(ShPersister *p,
                                        const char *cp_id,
                                        const void *data,
                                        size_t data_len) {
    if (!p || !cp_id || cp_id[0] == '\0') return SH_PERSIST_ERR_INVALID;
    if (data_len > 0 && !data) return SH_PERSIST_ERR_INVALID;
    if (data_len > SH_PERSIST_MAX_CHECKPOINT_BYTES) return SH_PERSIST_ERR_TOO_LARGE;

    pthread_mutex_lock(&p->lock);
    int rc = SH_PERSIST_ERR_UNCONFIGURED;

    if (p->has_redis) {
        char key[SH_PERSIST_KEY_MAX];
        rc = persister_build_key(p, "cp:", cp_id, key, sizeof(key));
        if (rc == SH_PERSIST_OK) {
            rc = persister_ensure_redis(p);
            if (rc == SH_PERSIST_OK) {
                rc = sh_redis_set_px(p->redis, key, data, data_len, p->ttl_ms);
                if (persister_is_transient_redis_err(rc) &&
                    persister_ensure_redis(p) == SH_PERSIST_OK) {
                    rc = sh_redis_set_px(p->redis, key, data, data_len, p->ttl_ms);
                }
            }
        }
        if (rc == SH_PERSIST_OK) {
            p->active_backend = SH_PERSIST_BACKEND_REDIS;
            pthread_mutex_unlock(&p->lock);
            return SH_PERSIST_OK;
        }
        persister_set_error(p, sh_redis_last_error(p->redis));
        if (!p->has_disk || !p->fallback_to_disk) {
            pthread_mutex_unlock(&p->lock);
            return rc;
        }
    }

    char path[SH_PERSIST_PATH_MAX + 300u];
    rc = persister_build_disk_path(p, "cp", cp_id, ".bin", path, sizeof(path));
    if (rc == SH_PERSIST_OK) {
        rc = atomic_write_file(path, data, data_len);
        if (rc == SH_PERSIST_OK) p->active_backend = SH_PERSIST_BACKEND_DISK;
    }

    pthread_mutex_unlock(&p->lock);
    return rc;
}

SH_API int sh_persister_load_checkpoint(ShPersister *p,
                                        const char *cp_id,
                                        uint8_t **out_data,
                                        size_t *out_len) {
    if (!p || !cp_id || cp_id[0] == '\0' || !out_data || !out_len) {
        return SH_PERSIST_ERR_INVALID;
    }
    *out_data = NULL;
    *out_len = 0;

    pthread_mutex_lock(&p->lock);
    int rc = SH_PERSIST_ERR_UNCONFIGURED;

    if (p->has_redis) {
        char key[SH_PERSIST_KEY_MAX];
        rc = persister_build_key(p, "cp:", cp_id, key, sizeof(key));
        if (rc == SH_PERSIST_OK) {
            rc = persister_ensure_redis(p);
            if (rc == SH_PERSIST_OK) {
                rc = sh_redis_get(p->redis, key, out_data, out_len);
                if (persister_is_transient_redis_err(rc) &&
                    persister_ensure_redis(p) == SH_PERSIST_OK) {
                    rc = sh_redis_get(p->redis, key, out_data, out_len);
                }
            }
            if (rc == SH_PERSIST_OK || rc == SH_PERSIST_ERR_NOT_FOUND) {
                p->active_backend = SH_PERSIST_BACKEND_REDIS;
                pthread_mutex_unlock(&p->lock);
                return rc;
            }
        }
        persister_set_error(p, sh_redis_last_error(p->redis));
        if (!p->has_disk || !p->fallback_to_disk) {
            pthread_mutex_unlock(&p->lock);
            return rc;
        }
    }

    char path[SH_PERSIST_PATH_MAX + 300u];
    rc = persister_build_disk_path(p, "cp", cp_id, ".bin", path, sizeof(path));
    if (rc == SH_PERSIST_OK) {
        rc = read_entire_file(path, out_data, out_len);
        if (rc == SH_PERSIST_OK) p->active_backend = SH_PERSIST_BACKEND_DISK;
    }

    pthread_mutex_unlock(&p->lock);
    return rc;
}

SH_API int sh_persister_del_checkpoint(ShPersister *p, const char *cp_id) {
    if (!p || !cp_id || cp_id[0] == '\0') return SH_PERSIST_ERR_INVALID;

    pthread_mutex_lock(&p->lock);
    int rc = SH_PERSIST_ERR_UNCONFIGURED;

    if (p->has_redis) {
        char key[SH_PERSIST_KEY_MAX];
        rc = persister_build_key(p, "cp:", cp_id, key, sizeof(key));
        if (rc == SH_PERSIST_OK) {
            rc = persister_ensure_redis(p);
            if (rc == SH_PERSIST_OK) {
                rc = sh_redis_del(p->redis, key, NULL);
                if (persister_is_transient_redis_err(rc) &&
                    persister_ensure_redis(p) == SH_PERSIST_OK) {
                    rc = sh_redis_del(p->redis, key, NULL);
                }
            }
        }
        if (rc == SH_PERSIST_OK) {
            p->active_backend = SH_PERSIST_BACKEND_REDIS;
            pthread_mutex_unlock(&p->lock);
            return SH_PERSIST_OK;
        }
        persister_set_error(p, sh_redis_last_error(p->redis));
        if (!p->has_disk || !p->fallback_to_disk) {
            pthread_mutex_unlock(&p->lock);
            return rc;
        }
    }

    char path[SH_PERSIST_PATH_MAX + 300u];
    rc = persister_build_disk_path(p, "cp", cp_id, ".bin", path, sizeof(path));
    if (rc == SH_PERSIST_OK) {
        rc = unlink_idempotent(path);
        if (rc == SH_PERSIST_OK) p->active_backend = SH_PERSIST_BACKEND_DISK;
    }

    pthread_mutex_unlock(&p->lock);
    return rc;
}
