#define _GNU_SOURCE

#include "stronghold/sh_server.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

/* =========================================================================
 * Internal Constants & Helpers
 * ========================================================================= */

#define SH_SRV_EPOLL_MAX_EVENTS   256
#define SH_SRV_RX_SLAB_BYTES      8192u
#define SH_SRV_TX_SLAB_BYTES      16384u
#define SH_SRV_SLAB_CHUNK_BLOCKS  64u
#define SH_SRV_BROADCAST_INIT_CAP (128u * 1024u)
#define SH_SRV_JSON_TMP_CAP       (128u * 1024u)
#define SH_SRV_WS_GUID            "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
#define SH_SRV_WS_GUID_LEN        36u

static inline int64_t srv_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static inline int64_t srv_mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static inline uint32_t srv_fnv1a_32(const char *s, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        h ^= (uint8_t)s[i];
        h *= 16777619u;
    }
    return h ? h : 1u;
}

static inline uint64_t srv_hash_u32(uint32_t v) {
    uint64_t x = (uint64_t)v + UINT64_C(0x9E3779B97F4A7C15);
    x = (x ^ (x >> 30)) * UINT64_C(0xBF58476D1CE4E5B9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94D049BB133111EB);
    return x ^ (x >> 31);
}

static inline uint32_t rotl32(uint32_t x, unsigned int n) {
    return (x << n) | (x >> (32u - n));
}

static uint64_t srv_read_rss_kb(void) {
    FILE *f = fopen("/proc/self/statm", "r");
    if (!f) return 0u;
    unsigned long size_pages = 0, rss_pages = 0;
    int matched = fscanf(f, "%lu %lu", &size_pages, &rss_pages);
    fclose(f);
    if (matched < 2) return 0u;
    long page_sz = sysconf(_SC_PAGESIZE);
    if (page_sz <= 0) page_sz = 4096;
    return ((uint64_t)rss_pages * (uint64_t)page_sz) / 1024u;
}

/* =========================================================================
 * Part 1: Embedded Pure-C RFC 3174 SHA-1, RFC 4648 Base64 & RFC 6455 Accept
 * ========================================================================= */

static void sha1_transform(uint32_t state[5], const uint8_t block[64]) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4 + 0] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8)  |
               ((uint32_t)block[i * 4 + 3]);
    }
    for (int i = 16; i < 80; i++) {
        w[i] = rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1u);
    }

    uint32_t a = state[0];
    uint32_t b = state[1];
    uint32_t c = state[2];
    uint32_t d = state[3];
    uint32_t e = state[4];

    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) {
            f = (b & c) | ((~b) & d);
            k = 0x5A827999u;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1u;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCu;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6u;
        }
        uint32_t tmp = rotl32(a, 5u) + f + e + k + w[i];
        e = d;
        d = c;
        c = rotl32(b, 30u);
        b = a;
        a = tmp;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

SH_API void sh_sha1(const uint8_t *data, size_t len, uint8_t out_digest[20]) {
    uint32_t state[5] = {
        0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u
    };

    size_t i = 0;
    while (i + 64u <= len) {
        sha1_transform(state, data + i);
        i += 64u;
    }

    uint8_t tail[128];
    memset(tail, 0, sizeof(tail));
    size_t rem = len - i;
    if (rem > 0u && data) {
        memcpy(tail, data + i, rem);
    }
    tail[rem] = 0x80u;
    size_t pad_len = (rem < 56u) ? 64u : 128u;
    uint64_t bit_len = (uint64_t)len * 8u;
    for (int b = 0; b < 8; b++) {
        tail[pad_len - 1u - (size_t)b] = (uint8_t)((bit_len >> (b * 8)) & 0xFFu);
    }
    sha1_transform(state, tail);
    if (pad_len == 128u) {
        sha1_transform(state, tail + 64u);
    }

    for (int j = 0; j < 5; j++) {
        out_digest[j * 4 + 0] = (uint8_t)((state[j] >> 24) & 0xFFu);
        out_digest[j * 4 + 1] = (uint8_t)((state[j] >> 16) & 0xFFu);
        out_digest[j * 4 + 2] = (uint8_t)((state[j] >> 8)  & 0xFFu);
        out_digest[j * 4 + 3] = (uint8_t)(state[j] & 0xFFu);
    }
}

SH_API size_t sh_base64_encode(const uint8_t *in, size_t in_len, char *out, size_t out_cap) {
    static const char tbl[64] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t enc_len = ((in_len + 2u) / 3u) * 4u;
    if (!out || out_cap <= enc_len) return 0u;

    size_t o = 0;
    size_t i = 0;
    while (i + 3u <= in_len) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1u] << 8) | (uint32_t)in[i + 2u];
        out[o++] = tbl[(v >> 18) & 0x3Fu];
        out[o++] = tbl[(v >> 12) & 0x3Fu];
        out[o++] = tbl[(v >> 6)  & 0x3Fu];
        out[o++] = tbl[v & 0x3Fu];
        i += 3u;
    }
    size_t rem = in_len - i;
    if (rem == 1u) {
        uint32_t v = (uint32_t)in[i] << 16;
        out[o++] = tbl[(v >> 18) & 0x3Fu];
        out[o++] = tbl[(v >> 12) & 0x3Fu];
        out[o++] = '=';
        out[o++] = '=';
    } else if (rem == 2u) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1u] << 8);
        out[o++] = tbl[(v >> 18) & 0x3Fu];
        out[o++] = tbl[(v >> 12) & 0x3Fu];
        out[o++] = tbl[(v >> 6)  & 0x3Fu];
        out[o++] = '=';
    }
    out[o] = '\0';
    return o;
}

SH_API bool sh_ws_compute_accept(const char *client_key, size_t key_len, char out_accept[29]) {
    if (!client_key || key_len == 0u || key_len > 96u || !out_accept) return false;
    uint8_t combined[160];
    memcpy(combined, client_key, key_len);
    memcpy(combined + key_len, SH_SRV_WS_GUID, SH_SRV_WS_GUID_LEN);
    uint8_t digest[20];
    sh_sha1(combined, key_len + SH_SRV_WS_GUID_LEN, digest);
    return sh_base64_encode(digest, sizeof(digest), out_accept, 29u) == 28u;
}

/* =========================================================================
 * Part 2: Zero-Malloc-Per-Packet Buffer Slab Pool
 * ========================================================================= */

typedef struct ShBufSlabChunk {
    struct ShBufSlabChunk *next;
    uint8_t                data[];
} ShBufSlabChunk;

typedef struct ShBufSlab {
    size_t          block_size;
    void           *free_head;
    ShBufSlabChunk *chunks;
} ShBufSlab;

static void slab_init(ShBufSlab *slab, size_t block_size) {
    slab->block_size = block_size;
    slab->free_head = NULL;
    slab->chunks = NULL;
}

static void slab_destroy(ShBufSlab *slab) {
    ShBufSlabChunk *c = slab->chunks;
    while (c) {
        ShBufSlabChunk *next = c->next;
        free(c);
        c = next;
    }
    slab->chunks = NULL;
    slab->free_head = NULL;
}

static uint8_t *slab_alloc(ShBufSlab *slab) {
    if (!slab->free_head) {
        size_t alloc_sz = sizeof(ShBufSlabChunk) + slab->block_size * SH_SRV_SLAB_CHUNK_BLOCKS;
        ShBufSlabChunk *chunk = (ShBufSlabChunk *)malloc(alloc_sz);
        if (!chunk) return NULL;
        chunk->next = slab->chunks;
        slab->chunks = chunk;
        for (size_t i = 0; i < SH_SRV_SLAB_CHUNK_BLOCKS; i++) {
            uint8_t *blk = chunk->data + i * slab->block_size;
            void *prev = slab->free_head;
            memcpy(blk, &prev, sizeof(prev));
            slab->free_head = blk;
        }
    }
    uint8_t *blk = (uint8_t *)slab->free_head;
    void *next = NULL;
    memcpy(&next, blk, sizeof(next));
    slab->free_head = next;
    return blk;
}

static void slab_free(ShBufSlab *slab, uint8_t *blk) {
    if (!blk) return;
    void *prev = slab->free_head;
    memcpy(blk, &prev, sizeof(prev));
    slab->free_head = blk;
}

/* =========================================================================
 * Part 3: Connection Slab & Server Structs
 * ========================================================================= */

typedef enum ShConnState {
    SH_CONN_FREE    = 0,
    SH_CONN_HTTP    = 1,
    SH_CONN_WS      = 2,
    SH_CONN_CLUSTER = 3
} ShConnState;

typedef struct ShConn {
    int             fd;
    uint32_t        conn_id;       /* 1-based slot id */
    uint8_t         state;         /* ShConnState */
    bool            active;
    bool            alive;
    bool            epoll_out_armed;
    bool            close_after_tx;
    bool            corked;
    bool            use_lanes;
    bool            rx_heap;
    bool            tx_heap;
    bool            frag_active;

    /* RX buffer */
    uint8_t        *rx_buf;
    size_t          rx_cap;
    size_t          rx_len;

    /* Fragment reassembly buffer (allocated lazily only for fragmented WS messages) */
    uint8_t        *frag_buf;
    size_t          frag_cap;
    size_t          frag_len;

    /* TX circular ring buffer */
    uint8_t        *tx_buf;
    size_t          tx_cap;
    size_t          tx_head;
    size_t          tx_len;

    /* Zero-copy static sendfile state */
    int             static_fd;
    off_t           static_offset;
    size_t          static_remaining;

    /* Heartbeat wheel intrusive doubly-linked list */
    int32_t         hb_slice;      /* -1 when not in wheel */
    int32_t         hb_prev;
    int32_t         hb_next;

    /* Protocol & session linkage */
    int32_t         session_idx;
    uint32_t        session_id;
    uint64_t        addr_hash;
    ShConnRateLimit rl;
    ShLaneBundle    lanes;
    char            subprotocol[SH_SERVER_SUBPROTO_MAX];
} ShConn;

struct ShServer {
    ShServerConfig  cfg;
    int             listen_fd;
    int             epoll_fd;
    int             timer_fd;
    int             wakeup_fd;
    uint16_t        bound_port;
    atomic_bool     stop_flag;
    int64_t         started_mono_ms;

    /* Static asset root */
    bool            has_public_root;
    char            public_root[PATH_MAX];
    size_t          public_root_len;

    /* Slab-allocated connection pool + O(1) maps */
    ShConn         *conns;
    uint32_t        max_conns;
    int32_t        *conn_free;
    uint32_t        conn_free_top;
    int32_t        *fd_to_conn;
    int             fd_map_cap;
    int32_t        *session_to_conn;
    uint32_t        session_map_cap;

    /* Zero-malloc-per-packet buffer slabs */
    ShBufSlab       rx_slab;
    ShBufSlab       tx_slab;

    /* 30-slice heartbeat wheel */
    int32_t        *hb_heads;
    uint32_t        hb_slices;
    uint32_t        hb_cursor;

    /* Shared scratch buffers (single-buffer broadcast & JSON encoding) */
    uint8_t        *bcast_buf;
    size_t          bcast_cap;
    char           *json_tmp;
    size_t          json_tmp_cap;

    /* Subsystems */
    ShLobby        *lobby;
    ShMatchmaker   *mm;
    ShStateDelta   *delta;
    uint32_t        presence_cursor;
    uint64_t        auto_pid_seq;

    /* Telemetry counters */
    ShServerStats   stats;
};

/* =========================================================================
 * Part 4: Socket / Epoll / TX Ring / Heartbeat Wheel Primitives
 * ========================================================================= */

static void fd_set_cork(ShConn *c, bool enable) {
    if (c->corked == enable || c->fd < 0) return;
    int v = enable ? 1 : 0;
    (void)setsockopt(c->fd, IPPROTO_TCP, TCP_CORK, &v, sizeof(v));
    c->corked = enable;
}

static bool fd_map_ensure(ShServer *srv, int fd) {
    if (fd < 0) return false;
    if (fd < srv->fd_map_cap) return true;
    int ncap = srv->fd_map_cap ? srv->fd_map_cap : 1024;
    while (ncap <= fd) {
        if (ncap > (INT_MAX / 2)) return false;
        ncap *= 2;
    }
    int32_t *nmap = (int32_t *)realloc(srv->fd_to_conn, (size_t)ncap * sizeof(int32_t));
    if (!nmap) return false;
    for (int i = srv->fd_map_cap; i < ncap; i++) nmap[i] = -1;
    srv->fd_to_conn = nmap;
    srv->fd_map_cap = ncap;
    return true;
}

static bool session_map_ensure(ShServer *srv, int32_t sidx) {
    if (sidx < 0) return false;
    uint32_t u = (uint32_t)sidx;
    if (u < srv->session_map_cap) return true;
    uint32_t ncap = srv->session_map_cap ? srv->session_map_cap : 256u;
    while (ncap <= u) ncap *= 2u;
    int32_t *nmap = (int32_t *)realloc(srv->session_to_conn, (size_t)ncap * sizeof(int32_t));
    if (!nmap) return false;
    for (uint32_t i = srv->session_map_cap; i < ncap; i++) nmap[i] = -1;
    srv->session_to_conn = nmap;
    srv->session_map_cap = ncap;
    return true;
}

static void hb_wheel_add(ShServer *srv, int32_t idx) {
    ShConn *c = &srv->conns[idx];
    if (c->hb_slice >= 0) return;
    int32_t slice = (int32_t)((uint32_t)idx % srv->hb_slices);
    int32_t head = srv->hb_heads[slice];
    c->hb_slice = slice;
    c->hb_prev = -1;
    c->hb_next = head;
    if (head >= 0) {
        srv->conns[head].hb_prev = idx;
    }
    srv->hb_heads[slice] = idx;
}

static void hb_wheel_remove(ShServer *srv, int32_t idx) {
    ShConn *c = &srv->conns[idx];
    if (c->hb_slice < 0) return;
    int32_t slice = c->hb_slice;
    if (c->hb_prev >= 0) {
        srv->conns[c->hb_prev].hb_next = c->hb_next;
    } else {
        srv->hb_heads[slice] = c->hb_next;
    }
    if (c->hb_next >= 0) {
        srv->conns[c->hb_next].hb_prev = c->hb_prev;
    }
    c->hb_slice = -1;
    c->hb_prev = -1;
    c->hb_next = -1;
}

static void conn_update_epoll(ShServer *srv, ShConn *c) {
    if (!c->active || c->fd < 0) return;
    bool want_out = (c->tx_len > 0u) || (c->static_fd >= 0);
    if (want_out == c->epoll_out_armed) return;
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN | EPOLLRDHUP | EPOLLERR | EPOLLHUP | (want_out ? EPOLLOUT : 0u);
    ev.data.fd = c->fd;
    if (epoll_ctl(srv->epoll_fd, EPOLL_CTL_MOD, c->fd, &ev) == 0) {
        c->epoll_out_armed = want_out;
    }
}

static void broadcast_room_state(ShServer *srv, int32_t room_idx, int64_t now_ms);
static void conn_close(ShServer *srv, int32_t idx);

static bool tx_ring_grow(ShServer *srv, ShConn *c, size_t need_total) {
    if (need_total > srv->cfg.hard_buffer_bytes) return false;
    size_t ncap = c->tx_cap ? c->tx_cap : SH_SRV_TX_SLAB_BYTES;
    while (ncap < need_total) {
        if (ncap > (srv->cfg.hard_buffer_bytes / 2u)) {
            ncap = srv->cfg.hard_buffer_bytes;
            break;
        }
        ncap *= 2u;
    }
    uint8_t *nbuf = (uint8_t *)malloc(ncap);
    if (!nbuf) return false;
    if (c->tx_len > 0u) {
        size_t first = c->tx_cap - c->tx_head;
        if (first > c->tx_len) first = c->tx_len;
        memcpy(nbuf, c->tx_buf + c->tx_head, first);
        if (c->tx_len > first) {
            memcpy(nbuf + first, c->tx_buf, c->tx_len - first);
        }
    }
    if (c->tx_heap) {
        free(c->tx_buf);
    } else if (c->tx_buf) {
        slab_free(&srv->tx_slab, c->tx_buf);
    }
    c->tx_buf = nbuf;
    c->tx_cap = ncap;
    c->tx_head = 0u;
    c->tx_heap = true;
    return true;
}

static bool tx_ring_append(ShServer *srv, ShConn *c, const uint8_t *data, size_t len) {
    if (len == 0u) return true;
    if (c->tx_len + len > srv->cfg.hard_buffer_bytes) {
        srv->stats.backpressure_closes++;
        return false;
    }
    if (c->tx_len + len > c->tx_cap) {
        if (!tx_ring_grow(srv, c, c->tx_len + len)) {
            srv->stats.backpressure_closes++;
            return false;
        }
    }
    size_t tail = (c->tx_head + c->tx_len) % c->tx_cap;
    size_t first = c->tx_cap - tail;
    if (first > len) first = len;
    memcpy(c->tx_buf + tail, data, first);
    if (len > first) {
        memcpy(c->tx_buf, data + first, len - first);
    }
    c->tx_len += len;
    return true;
}

/* Flush queued TX ring bytes via writev + optional zero-copy sendfile.
 * Returns false if connection encountered a fatal error and was closed. */
static bool conn_flush_tx(ShServer *srv, int32_t idx) {
    ShConn *c = &srv->conns[idx];
    if (!c->active || c->fd < 0) return false;

    while (c->tx_len > 0u) {
        struct iovec iov[2];
        int iovcnt = 1;
        size_t first = c->tx_cap - c->tx_head;
        if (first > c->tx_len) first = c->tx_len;
        iov[0].iov_base = c->tx_buf + c->tx_head;
        iov[0].iov_len = first;
        if (c->tx_len > first) {
            iov[1].iov_base = c->tx_buf;
            iov[1].iov_len = c->tx_len - first;
            iovcnt = 2;
        }
        ssize_t n = writev(c->fd, iov, iovcnt);
        if (n > 0) {
            size_t un = (size_t)n;
            c->tx_head = (c->tx_head + un) % c->tx_cap;
            c->tx_len -= un;
            if (c->tx_len == 0u) c->tx_head = 0u;
            srv->stats.tx_bytes += un;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        } else {
            conn_close(srv, idx);
            return false;
        }
    }

    if (c->tx_len == 0u && c->static_fd >= 0) {
        while (c->static_remaining > 0u) {
            size_t chunk = c->static_remaining > (256u * 1024u)
                               ? (256u * 1024u)
                               : c->static_remaining;
            ssize_t n = sendfile(c->fd, c->static_fd, &c->static_offset, chunk);
            if (n > 0) {
                c->static_remaining -= (size_t)n;
                srv->stats.tx_bytes += (size_t)n;
            } else if (n == 0) {
                c->static_remaining = 0u;
                break;
            } else if (errno == EINTR) {
                continue;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            } else {
                conn_close(srv, idx);
                return false;
            }
        }
        if (c->static_remaining == 0u) {
            close(c->static_fd);
            c->static_fd = -1;
            fd_set_cork(c, false);
            srv->stats.static_files_served++;
        }
    }

    if (c->tx_len == 0u && c->static_fd < 0 && c->close_after_tx) {
        conn_close(srv, idx);
        return false;
    }

    conn_update_epoll(srv, c);
    return true;
}

/* Fast-path raw send: direct write if TX ring is empty, else ring append + EPOLLOUT. */
static bool conn_send_raw(ShServer *srv, int32_t idx, const uint8_t *data, size_t len) {
    ShConn *c = &srv->conns[idx];
    if (!c->active || c->fd < 0 || len == 0u) return false;

    size_t offset = 0u;
    if (c->tx_len == 0u && c->static_fd < 0) {
        while (offset < len) {
            ssize_t n = write(c->fd, data + offset, len - offset);
            if (n > 0) {
                offset += (size_t)n;
                srv->stats.tx_bytes += (size_t)n;
            } else if (n < 0 && errno == EINTR) {
                continue;
            } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                break;
            } else {
                conn_close(srv, idx);
                return false;
            }
        }
    }
    if (offset < len) {
        if (!tx_ring_append(srv, c, data + offset, len - offset)) {
            conn_close(srv, idx);
            return false;
        }
        conn_update_epoll(srv, c);
    }
    return true;
}

/* Send a pre-encoded WS frame respecting snap_drop_bytes and hard_buffer_bytes. */
static bool conn_send_preencoded_ws(
    ShServer *srv, int32_t idx, const uint8_t *frame, size_t frame_len, bool droppable_snap)
{
    ShConn *c = &srv->conns[idx];
    if (!c->active || (c->state != SH_CONN_WS && c->state != SH_CONN_CLUSTER)) return false;

    if (droppable_snap && (c->tx_len + frame_len > srv->cfg.snap_drop_bytes)) {
        srv->stats.dropped_snaps++;
        return false;
    }
    if (c->tx_len + frame_len > srv->cfg.hard_buffer_bytes) {
        srv->stats.backpressure_closes++;
        conn_close(srv, idx);
        return false;
    }
    if (!conn_send_raw(srv, idx, frame, frame_len)) {
        return false;
    }
    srv->stats.tx_frames++;
    return true;
}

static bool conn_send_ws_frame(
    ShServer *srv, int32_t idx, uint8_t opcode, const uint8_t *payload, size_t payload_len,
    bool droppable_snap)
{
    ShConn *c = &srv->conns[idx];
    if (!c->active || (c->state != SH_CONN_WS && c->state != SH_CONN_CLUSTER)) return false;

    if (droppable_snap && (c->tx_len + payload_len + 10u > srv->cfg.snap_drop_bytes)) {
        srv->stats.dropped_snaps++;
        return false;
    }
    if (c->tx_len + payload_len + 10u > srv->cfg.hard_buffer_bytes) {
        srv->stats.backpressure_closes++;
        conn_close(srv, idx);
        return false;
    }

    uint8_t hdr[10];
    size_t hlen = sh_ws_encode_header(hdr, opcode, true, false, (uint64_t)payload_len);

    if (c->tx_len == 0u && c->static_fd < 0) {
        struct iovec iov[2];
        int iovcnt = 1;
        iov[0].iov_base = hdr;
        iov[0].iov_len = hlen;
        if (payload_len > 0u) {
            iov[1].iov_base = (void *)(uintptr_t)payload;
            iov[1].iov_len = payload_len;
            iovcnt = 2;
        }
        ssize_t n = writev(c->fd, iov, iovcnt);
        if (n >= 0) {
            size_t un = (size_t)n;
            srv->stats.tx_bytes += un;
            if (un == hlen + payload_len) {
                srv->stats.tx_frames++;
                return true;
            }
            if (un < hlen) {
                if (!tx_ring_append(srv, c, hdr + un, hlen - un) ||
                    (payload_len > 0u && !tx_ring_append(srv, c, payload, payload_len))) {
                    conn_close(srv, idx);
                    return false;
                }
            } else {
                size_t p_sent = un - hlen;
                if (!tx_ring_append(srv, c, payload + p_sent, payload_len - p_sent)) {
                    conn_close(srv, idx);
                    return false;
                }
            }
            conn_update_epoll(srv, c);
            srv->stats.tx_frames++;
            return true;
        } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            conn_close(srv, idx);
            return false;
        }
    }

    if (!tx_ring_append(srv, c, hdr, hlen) ||
        (payload_len > 0u && !tx_ring_append(srv, c, payload, payload_len))) {
        conn_close(srv, idx);
        return false;
    }
    conn_update_epoll(srv, c);
    srv->stats.tx_frames++;
    return true;
}

static void conn_send_ws_close(ShServer *srv, int32_t idx, uint16_t code, const char *reason) {
    ShConn *c = &srv->conns[idx];
    if (!c->active || (c->state != SH_CONN_WS && c->state != SH_CONN_CLUSTER)) return;
    uint8_t buf[128];
    size_t len = 0u;
    if (code >= 1000u) {
        buf[0] = (uint8_t)(code >> 8);
        buf[1] = (uint8_t)(code & 0xFFu);
        len = 2u;
        if (reason) {
            size_t rlen = strlen(reason);
            if (rlen > 123u) rlen = 123u;
            memcpy(buf + 2u, reason, rlen);
            len += rlen;
        }
    }
    (void)conn_send_ws_frame(srv, idx, SH_WS_OP_CLOSE, buf, len, false);
}

static void conn_close(ShServer *srv, int32_t idx) {
    if (idx < 0 || (uint32_t)idx >= srv->max_conns) return;
    ShConn *c = &srv->conns[idx];
    if (!c->active) return;
    c->active = false;

    uint8_t prev_state = c->state;
    int fd = c->fd;
    int32_t sidx = c->session_idx;
    uint32_t sid = c->session_id;
    uint32_t cid = c->conn_id;

    hb_wheel_remove(srv, idx);

    if (fd >= 0) {
        (void)epoll_ctl(srv->epoll_fd, EPOLL_CTL_DEL, fd, NULL);
        if (fd < srv->fd_map_cap && srv->fd_to_conn[fd] == idx) {
            srv->fd_to_conn[fd] = -1;
        }
        close(fd);
        c->fd = -1;
    }

    if (c->static_fd >= 0) {
        close(c->static_fd);
        c->static_fd = -1;
    }
    c->static_remaining = 0u;

    if (c->use_lanes) {
        sh_lane_bundle_destroy(&c->lanes);
        c->use_lanes = false;
    }

    if (c->rx_buf) {
        if (c->rx_heap) free(c->rx_buf);
        else slab_free(&srv->rx_slab, c->rx_buf);
        c->rx_buf = NULL;
    }
    c->rx_cap = 0u;
    c->rx_len = 0u;
    c->rx_heap = false;

    if (c->tx_buf) {
        if (c->tx_heap) free(c->tx_buf);
        else slab_free(&srv->tx_slab, c->tx_buf);
        c->tx_buf = NULL;
    }
    c->tx_cap = 0u;
    c->tx_head = 0u;
    c->tx_len = 0u;
    c->tx_heap = false;

    if (c->frag_buf) {
        free(c->frag_buf);
        c->frag_buf = NULL;
    }
    c->frag_cap = 0u;
    c->frag_len = 0u;
    c->frag_active = false;

    c->state = SH_CONN_FREE;
    c->session_idx = -1;
    c->session_id = 0u;
    c->epoll_out_armed = false;
    c->close_after_tx = false;
    c->corked = false;

    if (srv->stats.active_conns > 0u) srv->stats.active_conns--;
    if (prev_state == SH_CONN_WS && srv->stats.ws_conns > 0u) srv->stats.ws_conns--;
    if (prev_state == SH_CONN_CLUSTER && srv->stats.cluster_conns > 0u) srv->stats.cluster_conns--;

    srv->conn_free[srv->conn_free_top++] = idx;

    /* Clean up subsystem state (safe after slot freed; no re-entry into this slot) */
    sh_delta_socket_remove(srv->delta, cid);

    if (sidx >= 0) {
        if ((uint32_t)sidx < srv->session_map_cap && srv->session_to_conn[sidx] == idx) {
            srv->session_to_conn[sidx] = -1;
        }
        int64_t now_ms = srv_now_ms();
        if (sid != 0u) {
            (void)sh_mm_remove_session(srv->mm, sid, SH_MM_REASON_DISCONNECTED, now_ms);
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, sidx);
        if (s) {
            int32_t ridx = s->room_idx;
            if (ridx >= 0) {
                (void)sh_lobby_set_connected(srv->lobby, sidx, false, now_ms);
                broadcast_room_state(srv, ridx, now_ms);
            } else {
                sh_lobby_unregister_session(srv->lobby, sidx, now_ms);
            }
        }
    }
}

/* =========================================================================
 * Part 5: Zero-Alloc JSON Helpers & Lobby/Matchmaker Message Router
 * ========================================================================= */

static size_t js_skip_ws(const uint8_t *s, size_t n, size_t i) {
    while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) i++;
    return i;
}

static size_t js_skip_string(const uint8_t *s, size_t n, size_t i) {
    if (i >= n || s[i] != '"') return SIZE_MAX;
    i++;
    while (i < n) {
        if (s[i] == '\\') {
            i += 2u;
            continue;
        }
        if (s[i] == '"') return i + 1u;
        i++;
    }
    return SIZE_MAX;
}

static size_t js_skip_value(const uint8_t *s, size_t n, size_t i) {
    i = js_skip_ws(s, n, i);
    if (i >= n) return SIZE_MAX;
    uint8_t c = s[i];
    if (c == '"') return js_skip_string(s, n, i);
    if (c == '{' || c == '[') {
        uint8_t open = c;
        uint8_t close = (c == '{') ? '}' : ']';
        int depth = 1;
        i++;
        while (i < n && depth > 0) {
            if (s[i] == '"') {
                i = js_skip_string(s, n, i);
                if (i == SIZE_MAX) return SIZE_MAX;
                continue;
            }
            if (s[i] == open) depth++;
            else if (s[i] == close) depth--;
            i++;
        }
        return (depth == 0) ? i : SIZE_MAX;
    }
    while (i < n && s[i] != ',' && s[i] != '}' && s[i] != ']' &&
           s[i] != ' ' && s[i] != '\t' && s[i] != '\r' && s[i] != '\n') {
        i++;
    }
    return i;
}

static bool js_find_field(
    const uint8_t *obj, size_t len, const char *key,
    const uint8_t **out_val, size_t *out_len)
{
    size_t klen = strlen(key);
    size_t i = js_skip_ws(obj, len, 0u);
    if (i >= len || obj[i] != '{') return false;
    i = js_skip_ws(obj, len, i + 1u);
    if (i < len && obj[i] == '}') return false;

    while (i < len) {
        if (obj[i] != '"') return false;
        size_t ks = i + 1u;
        size_t ke = js_skip_string(obj, len, i);
        if (ke == SIZE_MAX) return false;
        size_t cur_klen = (ke - 1u) - ks;

        i = js_skip_ws(obj, len, ke);
        if (i >= len || obj[i] != ':') return false;
        i = js_skip_ws(obj, len, i + 1u);
        size_t vs = i;
        size_t ve = js_skip_value(obj, len, i);
        if (ve == SIZE_MAX) return false;

        if (cur_klen == klen && memcmp(obj + ks, key, klen) == 0) {
            *out_val = obj + vs;
            *out_len = ve - vs;
            return true;
        }
        i = js_skip_ws(obj, len, ve);
        if (i >= len || obj[i] == '}') return false;
        if (obj[i] != ',') return false;
        i = js_skip_ws(obj, len, i + 1u);
    }
    return false;
}

static bool js_unescape_string(const uint8_t *val, size_t vlen, char *out, size_t out_cap) {
    if (!val || vlen < 2u || val[0] != '"' || val[vlen - 1u] != '"' || out_cap == 0u) return false;
    size_t o = 0u;
    for (size_t i = 1u; i + 1u < vlen && o + 1u < out_cap; i++) {
        if (val[i] == '\\' && i + 2u < vlen) {
            i++;
            switch (val[i]) {
                case '"':  out[o++] = '"';  break;
                case '\\': out[o++] = '\\'; break;
                case '/':  out[o++] = '/';  break;
                case 'n':  out[o++] = '\n'; break;
                case 'r':  out[o++] = '\r'; break;
                case 't':  out[o++] = '\t'; break;
                default:   out[o++] = (char)val[i]; break;
            }
        } else {
            out[o++] = (char)val[i];
        }
    }
    out[o] = '\0';
    return true;
}

static bool js_get_string(const uint8_t *obj, size_t len, const char *key, char *out, size_t cap) {
    const uint8_t *v = NULL;
    size_t vl = 0u;
    if (!js_find_field(obj, len, key, &v, &vl)) return false;
    return js_unescape_string(v, vl, out, cap);
}

static bool js_get_bool(const uint8_t *obj, size_t len, const char *key, bool *out) {
    const uint8_t *v = NULL;
    size_t vl = 0u;
    if (!js_find_field(obj, len, key, &v, &vl)) return false;
    if (vl == 4u && memcmp(v, "true", 4u) == 0)  { *out = true;  return true; }
    if (vl == 5u && memcmp(v, "false", 5u) == 0) { *out = false; return true; }
    return false;
}

static bool js_parse_i64(const uint8_t *v, size_t vl, int64_t *out) {
    if (!v || vl == 0u || vl > 20u) return false;
    char tmp[32];
    memcpy(tmp, v, vl);
    tmp[vl] = '\0';
    char *end = NULL;
    errno = 0;
    long long r = strtoll(tmp, &end, 10);
    if (errno != 0 || end != tmp + vl) return false;
    *out = (int64_t)r;
    return true;
}

static bool js_get_i64(const uint8_t *obj, size_t len, const char *key, int64_t *out) {
    const uint8_t *v = NULL;
    size_t vl = 0u;
    if (!js_find_field(obj, len, key, &v, &vl)) return false;
    return js_parse_i64(v, vl, out);
}

static bool js_get_mul_x100(const uint8_t *obj, size_t len, const char *key, uint16_t *out) {
    const uint8_t *v = NULL;
    size_t vl = 0u;
    if (!js_find_field(obj, len, key, &v, &vl)) return false;
    if (vl == 0u || vl > 16u) return false;
    char tmp[24];
    memcpy(tmp, v, vl);
    tmp[vl] = '\0';
    char *end = NULL;
    double d = strtod(tmp, &end);
    if (end != tmp + vl || d < 0.0 || d > 1000.0) return false;
    if (d <= 10.0 && d > 0.0) {
        *out = (uint16_t)(d * 100.0 + 0.5);
    } else {
        *out = (uint16_t)(d + 0.5);
    }
    return true;
}

static bool parse_difficulty_str(const char *s, uint8_t *out) {
    if (strcasecmp(s, "funny") == 0)  { *out = SH_DIFF_FUNNY;  return true; }
    if (strcasecmp(s, "normal") == 0) { *out = SH_DIFF_NORMAL; return true; }
    if (strcasecmp(s, "hard") == 0)   { *out = SH_DIFF_HARD;   return true; }
    if (strcasecmp(s, "abyss") == 0)  { *out = SH_DIFF_ABYSS;  return true; }
    return false;
}

static const char *diff_to_str(uint8_t d) {
    switch (d) {
        case SH_DIFF_FUNNY:  return "FUNNY";
        case SH_DIFF_NORMAL: return "NORMAL";
        case SH_DIFF_HARD:   return "HARD";
        case SH_DIFF_ABYSS:  return "ABYSS";
        default:             return "NORMAL";
    }
}

static const char *lobby_err_code(ShLobbyErr err) {
    switch (err) {
        case SH_LOBBY_OK:                    return "OK";
        case SH_LOBBY_ERR_BAD_MSG:           return "ERR.BAD_MSG";
        case SH_LOBBY_ERR_NOT_FOUND:         return "ERR.NOT_FOUND";
        case SH_LOBBY_ERR_NOT_IN_ROOM:       return "ERR.NOT_IN_ROOM";
        case SH_LOBBY_ERR_NOT_HOST:          return "ERR.NOT_HOST";
        case SH_LOBBY_ERR_ROOM_FULL:         return "ERR.ROOM_FULL";
        case SH_LOBBY_ERR_ROOM_STARTED:      return "ERR.ROOM_STARTED";
        case SH_LOBBY_ERR_QUEUED:            return "ERR.QUEUED";
        case SH_LOBBY_ERR_NOT_READY:         return "ERR.NOT_READY";
        case SH_LOBBY_ERR_SPECTATOR:         return "ERR.SPECTATOR";
        case SH_LOBBY_ERR_BAD_TARGET:        return "ERR.BAD_TARGET";
        case SH_LOBBY_ERR_LIMIT:             return "ERR.LIMIT";
        case SH_LOBBY_ERR_RATE:              return "ERR.RATE";
        case SH_LOBBY_ERR_MAINTENANCE:       return "ERR.MAINTENANCE";
        case SH_LOBBY_ERR_SERVER_FULL:       return "ERR.SERVER_FULL";
        case SH_LOBBY_ERR_ROOM_CODE_TAKEN:   return "ERR.ROOM_CODE_TAKEN";
        case SH_LOBBY_ERR_WRONG_PHASE:       return "ERR.WRONG_PHASE";
        case SH_LOBBY_ERR_CONTENT_NOT_READY: return "ERR.CONTENT_NOT_READY";
        case SH_LOBBY_ERR_NO_NODE:           return "ERR.NO_NODE";
        default:                             return "ERR.INTERNAL";
    }
}

static void parse_experimental_obj(
    const uint8_t *obj, size_t len,
    uint32_t *exp_flags, uint8_t *capacity,
    uint16_t *hp_mul, uint16_t *atk_mul)
{
    bool b = false;
    if ((js_get_bool(obj, len, "revivalEnabled", &b) || js_get_bool(obj, len, "revival", &b)) && b)
        *exp_flags |= SH_EXP_REVIVAL;
    if ((js_get_bool(obj, len, "disableSharedPool", &b) || js_get_bool(obj, len, "disableShared", &b)) && b)
        *exp_flags |= SH_EXP_DISABLE_SHARED;
    if (js_get_bool(obj, len, "disableDuckLord", &b) && b)   *exp_flags |= SH_EXP_DISABLE_DUCK_LORD;
    if (js_get_bool(obj, len, "disableLayerCap", &b) && b)   *exp_flags |= SH_EXP_DISABLE_LAYER_CAP;
    if (js_get_bool(obj, len, "disableHitLimit", &b) && b)   *exp_flags |= SH_EXP_DISABLE_HIT_LIMIT;
    if (js_get_bool(obj, len, "collabOps", &b) && b)         *exp_flags |= SH_EXP_COLLAB_OPS;
    if (js_get_bool(obj, len, "console", &b) && b)           *exp_flags |= SH_EXP_CONSOLE;
    if (js_get_bool(obj, len, "uniteHumansFirst", &b) && b)  *exp_flags |= SH_EXP_UNITE_HUMANS_FIRST;
    if (js_get_bool(obj, len, "staticPoolSplit", &b) && b)   *exp_flags |= SH_EXP_STATIC_POOL_SPLIT;
    if (js_get_bool(obj, len, "elo", &b) && b)               *exp_flags |= SH_EXP_ELO;

    int64_t cap = 0;
    if (capacity &&
        (js_get_i64(obj, len, "playerCapacity", &cap) || js_get_i64(obj, len, "capacity", &cap)) &&
        cap >= 1 && cap <= SH_LOBBY_MAX_SEATS) {
        *capacity = (uint8_t)cap;
    }
    if (hp_mul)  (void)js_get_mul_x100(obj, len, "enemyHpMul", hp_mul);
    if (atk_mul) (void)js_get_mul_x100(obj, len, "enemyAtkMul", atk_mul);
}

static size_t json_escape_str(char *dst, size_t dst_cap, const char *src) {
    size_t o = 0u;
    if (!dst || dst_cap == 0u) return 0u;
    for (size_t i = 0u; src && src[i] && o + 2u < dst_cap; i++) {
        unsigned char ch = (unsigned char)src[i];
        if (ch == '"' || ch == '\\') {
            dst[o++] = '\\';
            dst[o++] = (char)ch;
        } else if (ch >= 0x20u) {
            dst[o++] = (char)ch;
        }
    }
    dst[o] = '\0';
    return o;
}

static void send_err_json(
    ShServer *srv, int32_t idx, const char *code, const char *msg, const ShFrameInspect *insp)
{
    char buf[512];
    int n = 0;
    if (insp && insp->has_rid && insp->rid_raw_len > 0u && insp->rid_raw_len < 64u) {
        n = snprintf(buf, sizeof(buf),
                     "{\"t\":\"err\",\"code\":\"%s\",\"msg\":\"%s\",\"rid\":%.*s}",
                     code, msg ? msg : code,
                     (int)insp->rid_raw_len, (const char *)insp->rid_raw_ptr);
    } else {
        n = snprintf(buf, sizeof(buf),
                     "{\"t\":\"err\",\"code\":\"%s\",\"msg\":\"%s\"}",
                     code, msg ? msg : code);
    }
    if (n > 0 && (size_t)n < sizeof(buf)) {
        (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)buf, (size_t)n, false);
    }
}

/* Single-buffer broadcast of room.state to all connected humans + spectators in room_idx. */
static void broadcast_room_state(ShServer *srv, int32_t room_idx, int64_t now_ms) {
    const ShRoom *r = sh_lobby_get_room(srv->lobby, room_idx);
    if (!r) return;

    int32_t json_len = sh_lobby_emit_room_state_json(
        srv->lobby, room_idx, now_ms, srv->json_tmp, srv->json_tmp_cap);
    if (json_len <= 0) return;

    uint32_t targets[SH_LOBBY_MAX_SEATS + 64u];
    uint32_t tcount = 0u;

    for (uint8_t i = 0; i < r->capacity; i++) {
        const ShSeat *st = &r->seats[i];
        if (!st->occupied || st->is_bot || st->session_idx < 0) continue;
        if ((uint32_t)st->session_idx < srv->session_map_cap) {
            int32_t cidx = srv->session_to_conn[st->session_idx];
            if (cidx >= 0 && srv->conns[cidx].active && srv->conns[cidx].state == SH_CONN_WS) {
                targets[tcount++] = srv->conns[cidx].conn_id;
            }
        }
    }

    uint32_t spec_cnt = 0u;
    const ShSpectator *specs = sh_lobby_room_spectators(r, &spec_cnt);
    for (uint32_t i = 0; i < spec_cnt && tcount < (sizeof(targets) / sizeof(targets[0])); i++) {
        int32_t sidx = specs[i].session_idx;
        if (sidx >= 0 && (uint32_t)sidx < srv->session_map_cap) {
            int32_t cidx = srv->session_to_conn[sidx];
            if (cidx >= 0 && srv->conns[cidx].active && srv->conns[cidx].state == SH_CONN_WS) {
                targets[tcount++] = srv->conns[cidx].conn_id;
            }
        }
    }

    if (tcount > 0u) {
        (void)sh_server_broadcast_text(srv, targets, tcount, srv->json_tmp, (size_t)json_len, false);
    }
}

static bool type_eq(const ShFrameInspect *insp, const char *lit) {
    size_t n = strlen(lit);
    return insp->type_len == n && memcmp(insp->type_ptr, lit, n) == 0;
}

static void notify_mm_offer(ShServer *srv, int32_t offer_idx) {
    const ShMmOffer *off = sh_mm_get_offer(srv->mm, offer_idx);
    if (!off || !off->active) return;

    const char *dstr = diff_to_str(off->difficulty);
    for (uint8_t pi = 0; pi < off->party_count; pi++) {
        const ShMmParty *p = sh_mm_get_party(srv->mm, off->party_idxs[pi]);
        if (!p || !p->active) continue;
        for (uint8_t mi = 0; mi < p->size; mi++) {
            uint32_t sid = p->member_session_ids[mi];
            int32_t sidx = sh_lobby_find_session_by_id(srv->lobby, sid);
            if (sidx < 0 || (uint32_t)sidx >= srv->session_map_cap) continue;
            int32_t cidx = srv->session_to_conn[sidx];
            if (cidx < 0 || !srv->conns[cidx].active) continue;

            char msg[320];
            int n = snprintf(
                msg, sizeof(msg),
                "{\"t\":\"queue.offer\",\"offerId\":%u,\"ticketId\":%u,\"difficulty\":\"%s\","
                "\"capacity\":%u,\"required\":%u,\"deadlineMs\":%lld,\"accepted\":%u}",
                off->offer_id, p->member_ticket_ids[mi], dstr,
                (unsigned)off->required, (unsigned)off->required,
                (long long)off->deadline_ms, (unsigned)off->accepted_count);
            if (n > 0 && (size_t)n < sizeof(msg)) {
                (void)conn_send_ws_frame(srv, cidx, SH_WS_OP_TEXT, (const uint8_t *)msg, (size_t)n, false);
            }
        }
    }
}

static void handle_ws_text(
    ShServer *srv, int32_t idx, const uint8_t *payload, size_t payload_len, int64_t now_ms)
{
    ShConn *c = &srv->conns[idx];
    if (!c->active) return;

    ShFrameInspect insp;
    sh_net_inspect_frame(payload, payload_len, &insp);
    if (!insp.valid_utf8 || !insp.valid_object || !insp.has_type) {
        send_err_json(srv, idx, "ERR.BAD_MSG", "invalid json object", &insp);
        return;
    }

    if (!srv->cfg.disable_rate_limit) {
        const ShRateLimitConfig *rcfg = srv->cfg.has_rate_limit_cfg ? &srv->cfg.rate_limit_cfg : NULL;
        ShRateLimitResult rr = sh_ratelimit_take(&c->rl, (uint64_t)now_ms, insp.is_heavy, rcfg);
        if (rr == SH_RL_CLOSE_ABUSE) {
            srv->stats.rate_drops++;
            srv->stats.abuse_closes++;
            conn_send_ws_close(srv, idx, 1008u, "rate limit abuse");
            conn_close(srv, idx);
            return;
        }
        if (rr != SH_RL_ALLOW) {
            srv->stats.rate_drops++;
            send_err_json(srv, idx, "ERR.RATE", "rate limited", &insp);
            return;
        }
    }

    /* ---- ping -> pong ---- */
    if (type_eq(&insp, "ping")) {
        char resp[256];
        int64_t ts_val = 0;
        bool has_ts = js_get_i64(payload, payload_len, "ts", &ts_val);
        int n = 0;
        if (insp.has_rid && insp.rid_raw_len < 64u && has_ts) {
            n = snprintf(resp, sizeof(resp),
                         "{\"t\":\"pong\",\"serverNow\":%lld,\"ts\":%lld,\"rid\":%.*s}",
                         (long long)now_ms, (long long)ts_val,
                         (int)insp.rid_raw_len, (const char *)insp.rid_raw_ptr);
        } else if (insp.has_rid && insp.rid_raw_len < 64u) {
            n = snprintf(resp, sizeof(resp),
                         "{\"t\":\"pong\",\"serverNow\":%lld,\"rid\":%.*s}",
                         (long long)now_ms,
                         (int)insp.rid_raw_len, (const char *)insp.rid_raw_ptr);
        } else if (has_ts) {
            n = snprintf(resp, sizeof(resp),
                         "{\"t\":\"pong\",\"serverNow\":%lld,\"ts\":%lld}",
                         (long long)now_ms, (long long)ts_val);
        } else {
            n = snprintf(resp, sizeof(resp), "{\"t\":\"pong\",\"serverNow\":%lld}", (long long)now_ms);
        }
        if (n > 0 && (size_t)n < sizeof(resp)) {
            (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)resp, (size_t)n, false);
        }
        return;
    }

    /* ---- hello ---- */
    if (type_eq(&insp, "hello")) {
        char pid[SH_PLAYER_ID_MAX];
        char name[SH_PLAYER_NAME_MAX];
        bool want_delta = false;
        bool owner = false;
        if (!js_get_string(payload, payload_len, "playerId", pid, sizeof(pid)) || pid[0] == '\0') {
            snprintf(pid, sizeof(pid), "p%llu", (unsigned long long)(++srv->auto_pid_seq));
        }
        if (!js_get_string(payload, payload_len, "name", name, sizeof(name)) || name[0] == '\0') {
            snprintf(name, sizeof(name), "%s", pid);
        }
        (void)js_get_bool(payload, payload_len, "stateDelta", &want_delta);
        (void)js_get_bool(payload, payload_len, "owner", &owner);

        if (want_delta) {
            (void)sh_delta_socket_enable(srv->delta, c->conn_id, true);
        }

        int32_t sidx = c->session_idx;
        if (sidx < 0) {
            ShLobbyErr err = SH_LOBBY_OK;
            sidx = sh_lobby_register_session(srv->lobby, pid, name, c->addr_hash, owner, now_ms, &err);
            if (sidx < 0) {
                send_err_json(srv, idx, lobby_err_code(err), "session registration failed", &insp);
                return;
            }
            if (!session_map_ensure(srv, sidx)) {
                sh_lobby_unregister_session(srv->lobby, sidx, now_ms);
                send_err_json(srv, idx, "ERR.INTERNAL", "session map oom", &insp);
                return;
            }
            const ShSession *s = sh_lobby_get_session(srv->lobby, sidx);
            c->session_idx = sidx;
            c->session_id = s ? s->session_id : 0u;
            srv->session_to_conn[sidx] = idx;
        }

        const ShSession *s = sh_lobby_get_session(srv->lobby, sidx);
        char esc_pid[SH_PLAYER_ID_MAX * 2];
        char esc_name[SH_PLAYER_NAME_MAX * 2];
        json_escape_str(esc_pid, sizeof(esc_pid), s ? s->player_id : pid);
        json_escape_str(esc_name, sizeof(esc_name), s ? s->name : name);

        char resp[512];
        int n = 0;
        if (insp.has_rid && insp.rid_raw_len < 64u) {
            n = snprintf(
                resp, sizeof(resp),
                "{\"t\":\"hello.ok\",\"playerId\":\"%s\",\"name\":\"%s\",\"sessionId\":%u,"
                "\"online\":%u,\"stateDelta\":%s,\"serverNow\":%lld,\"rid\":%.*s}",
                esc_pid, esc_name, c->session_id, sh_lobby_online_count(srv->lobby),
                want_delta ? "true" : "false", (long long)now_ms,
                (int)insp.rid_raw_len, (const char *)insp.rid_raw_ptr);
        } else {
            n = snprintf(
                resp, sizeof(resp),
                "{\"t\":\"hello.ok\",\"playerId\":\"%s\",\"name\":\"%s\",\"sessionId\":%u,"
                "\"online\":%u,\"stateDelta\":%s,\"serverNow\":%lld}",
                esc_pid, esc_name, c->session_id, sh_lobby_online_count(srv->lobby),
                want_delta ? "true" : "false", (long long)now_ms);
        }
        if (n > 0 && (size_t)n < sizeof(resp)) {
            (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)resp, (size_t)n, false);
        }
        if (s && s->room_idx >= 0) {
            broadcast_room_state(srv, s->room_idx, now_ms);
        }
        return;
    }

    /* ---- room.list (works even before hello) ---- */
    if (type_eq(&insp, "room.list")) {
        int32_t raw_len = sh_lobby_emit_room_list_json(
            srv->lobby, srv->json_tmp + 64u, srv->json_tmp_cap - 128u);
        if (raw_len < 2 || srv->json_tmp[64u] != '{') {
            send_err_json(srv, idx, "ERR.INTERNAL", "room list encode failed", &insp);
            return;
        }
        /* Splice "t":"room.list", right after opening '{' (plus optional rid) */
        char prefix[128];
        int plen = 0;
        if (insp.has_rid && insp.rid_raw_len < 64u) {
            plen = snprintf(prefix, sizeof(prefix), "{\"t\":\"room.list\",\"rid\":%.*s,",
                            (int)insp.rid_raw_len, (const char *)insp.rid_raw_ptr);
        } else {
            plen = snprintf(prefix, sizeof(prefix), "{\"t\":\"room.list\",");
        }
        if (plen <= 0 || (size_t)plen > 64u) {
            send_err_json(srv, idx, "ERR.INTERNAL", "room list header overflow", &insp);
            return;
        }
        char *start = (srv->json_tmp + 65u) - plen;
        memcpy(start, prefix, (size_t)plen);
        size_t total = (size_t)plen + (size_t)(raw_len - 1);
        (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)start, total, false);
        return;
    }

    /* All remaining commands require a registered session */
    if (c->session_idx < 0) {
        send_err_json(srv, idx, "ERR.BAD_MSG", "send hello first", &insp);
        return;
    }

    /* ---- room.create ---- */
    if (type_eq(&insp, "room.create")) {
        ShLobbyRoomCreateOpts opts;
        memset(&opts, 0, sizeof(opts));
        opts.mode = SH_ROOM_COOP;
        opts.difficulty = SH_DIFF_NORMAL;
        opts.source = SH_SRC_PRIVATE;
        opts.enemy_hp_mul_x100 = 100u;
        opts.enemy_atk_mul_x100 = 100u;

        char mode_s[16];
        if (js_get_string(payload, payload_len, "mode", mode_s, sizeof(mode_s))) {
            if (strcasecmp(mode_s, "solo") == 0) opts.mode = SH_ROOM_SOLO;
            else if (strcasecmp(mode_s, "coop") == 0) opts.mode = SH_ROOM_COOP;
        }
        char diff_s[16];
        if (js_get_string(payload, payload_len, "difficulty", diff_s, sizeof(diff_s))) {
            uint8_t d = SH_DIFF_NORMAL;
            if (parse_difficulty_str(diff_s, &d)) opts.difficulty = d;
        }
        int64_t cap_v = 0;
        if (js_get_i64(payload, payload_len, "capacity", &cap_v) && cap_v >= 1 && cap_v <= SH_LOBBY_MAX_SEATS) {
            opts.capacity = (uint8_t)cap_v;
        }
        bool b = false;
        if (js_get_bool(payload, payload_len, "listed", &b)) opts.listed = b ? 1u : 0u;
        if (js_get_bool(payload, payload_len, "test", &b))   opts.test   = b ? 1u : 0u;
        if (js_get_bool(payload, payload_len, "modded", &b)) opts.modded = b ? 1u : 0u;

        char ver_s[SH_VERSION_STR_MAX];
        if (js_get_string(payload, payload_len, "version", ver_s, sizeof(ver_s)) && ver_s[0]) {
            opts.version_str = ver_s;
            opts.version_hash = srv_fnv1a_32(ver_s, strlen(ver_s));
        }
        char code_s[8];
        if (js_get_string(payload, payload_len, "code", code_s, sizeof(code_s)) && strlen(code_s) == 4u) {
            for (int k = 0; k < 4; k++) code_s[k] = (char)toupper((unsigned char)code_s[k]);
            opts.fixed_code = code_s;
        }

        const uint8_t *exp_v = NULL;
        size_t exp_vl = 0u;
        if (js_find_field(payload, payload_len, "experimental", &exp_v, &exp_vl) &&
            exp_vl >= 2u && exp_v[0] == '{') {
            parse_experimental_obj(exp_v, exp_vl, &opts.exp_flags, &opts.capacity,
                                   &opts.enemy_hp_mul_x100, &opts.enemy_atk_mul_x100);
        }

        ShLobbyErr err = SH_LOBBY_OK;
        int32_t room_idx = sh_lobby_create_room(srv->lobby, c->session_idx, &opts, now_ms, &err);
        if (room_idx < 0) {
            send_err_json(srv, idx, lobby_err_code(err), "room create failed", &insp);
            return;
        }
        broadcast_room_state(srv, room_idx, now_ms);
        return;
    }

    /* ---- room.join ---- */
    if (type_eq(&insp, "room.join")) {
        char code[8];
        if (!js_get_string(payload, payload_len, "code", code, sizeof(code)) || strlen(code) != 4u) {
            send_err_json(srv, idx, "ERR.BAD_MSG", "missing 4-char room code", &insp);
            return;
        }
        for (int k = 0; k < 4; k++) code[k] = (char)toupper((unsigned char)code[k]);
        if (!sh_room_code_valid(code)) {
            send_err_json(srv, idx, "ERR.BAD_MSG", "invalid room code", &insp);
            return;
        }
        uint32_t key = sh_room_code_pack(code);
        ShLobbyErr err = sh_lobby_join_room(srv->lobby, c->session_idx, key, now_ms);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "room join failed", &insp);
            return;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (s && s->room_idx >= 0) {
            broadcast_room_state(srv, s->room_idx, now_ms);
        }
        return;
    }

    /* ---- room.leave ---- */
    if (type_eq(&insp, "room.leave")) {
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        int32_t prev_room = s ? s->room_idx : -1;
        bool disposed = false;
        ShLobbyErr err = sh_lobby_leave_room(srv->lobby, c->session_idx, now_ms, &disposed);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "room leave failed", &insp);
            return;
        }
        char resp[128];
        int n = (insp.has_rid && insp.rid_raw_len < 64u)
                    ? snprintf(resp, sizeof(resp), "{\"t\":\"room.left\",\"rid\":%.*s}",
                               (int)insp.rid_raw_len, (const char *)insp.rid_raw_ptr)
                    : snprintf(resp, sizeof(resp), "{\"t\":\"room.left\"}");
        if (n > 0 && (size_t)n < sizeof(resp)) {
            (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)resp, (size_t)n, false);
        }
        if (!disposed && prev_room >= 0) {
            broadcast_room_state(srv, prev_room, now_ms);
        }
        return;
    }

    /* ---- room.ready ---- */
    if (type_eq(&insp, "room.ready")) {
        bool ready = true;
        (void)js_get_bool(payload, payload_len, "ready", &ready);
        ShLobbyErr err = sh_lobby_set_ready(srv->lobby, c->session_idx, ready);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "room ready failed", &insp);
            return;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (s && s->room_idx >= 0) {
            broadcast_room_state(srv, s->room_idx, now_ms);
        }
        return;
    }

    /* ---- room.addBot ---- */
    if (type_eq(&insp, "room.addBot")) {
        char bname[SH_PLAYER_NAME_MAX] = "Bot";
        char band[SH_BAND_ID_MAX] = "";
        (void)js_get_string(payload, payload_len, "name", bname, sizeof(bname));
        (void)js_get_string(payload, payload_len, "band", band, sizeof(band));
        int8_t seat_out = -1;
        ShLobbyErr err = sh_lobby_add_bot(
            srv->lobby, c->session_idx, bname, band[0] ? band : NULL, &seat_out);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "add bot failed", &insp);
            return;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (s && s->room_idx >= 0) {
            broadcast_room_state(srv, s->room_idx, now_ms);
        }
        return;
    }

    /* ---- room.removeBot ---- */
    if (type_eq(&insp, "room.removeBot")) {
        int64_t seat = -1;
        if (!js_get_i64(payload, payload_len, "seat", &seat) || seat < 0 || seat >= SH_LOBBY_MAX_SEATS) {
            send_err_json(srv, idx, "ERR.BAD_MSG", "invalid seat index", &insp);
            return;
        }
        ShLobbyErr err = sh_lobby_remove_bot(srv->lobby, c->session_idx, (int8_t)seat);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "remove bot failed", &insp);
            return;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (s && s->room_idx >= 0) {
            broadcast_room_state(srv, s->room_idx, now_ms);
        }
        return;
    }

    /* ---- room.setExperimental ---- */
    if (type_eq(&insp, "room.setExperimental")) {
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        const ShRoom *r = (s && s->room_idx >= 0) ? sh_lobby_get_room(srv->lobby, s->room_idx) : NULL;
        uint32_t exp_flags = 0u;
        uint8_t new_cap = r ? r->capacity : SH_LOBBY_DEFAULT_CAPACITY;
        uint16_t hp_mul = 100u;
        uint16_t atk_mul = 100u;

        const uint8_t *exp_v = NULL;
        size_t exp_vl = 0u;
        if (js_find_field(payload, payload_len, "experimental", &exp_v, &exp_vl) &&
            exp_vl >= 2u && exp_v[0] == '{') {
            parse_experimental_obj(exp_v, exp_vl, &exp_flags, &new_cap, &hp_mul, &atk_mul);
        } else {
            parse_experimental_obj(payload, payload_len, &exp_flags, &new_cap, &hp_mul, &atk_mul);
        }

        ShLobbyErr err = sh_lobby_set_experimental(
            srv->lobby, c->session_idx, exp_flags, new_cap, hp_mul, atk_mul);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "set experimental failed", &insp);
            return;
        }
        if (s && s->room_idx >= 0) {
            broadcast_room_state(srv, s->room_idx, now_ms);
        }
        return;
    }

    /* ---- room.setListed ---- */
    if (type_eq(&insp, "room.setListed")) {
        bool listed = false;
        if (!js_get_bool(payload, payload_len, "listed", &listed)) {
            send_err_json(srv, idx, "ERR.BAD_MSG", "missing listed bool", &insp);
            return;
        }
        ShLobbyErr err = sh_lobby_set_listed(srv->lobby, c->session_idx, listed);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "set listed failed", &insp);
            return;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (s && s->room_idx >= 0) {
            broadcast_room_state(srv, s->room_idx, now_ms);
        }
        return;
    }

    /* ---- room.spectate ---- */
    if (type_eq(&insp, "room.spectate")) {
        char code[8];
        ShLobbyErr err = SH_LOBBY_OK;
        if (js_get_string(payload, payload_len, "code", code, sizeof(code)) && strlen(code) == 4u) {
            for (int k = 0; k < 4; k++) code[k] = (char)toupper((unsigned char)code[k]);
            if (!sh_room_code_valid(code)) {
                send_err_json(srv, idx, "ERR.BAD_MSG", "invalid room code", &insp);
                return;
            }
            err = sh_lobby_spectate(srv->lobby, c->session_idx, sh_room_code_pack(code));
        } else {
            err = sh_lobby_become_spectator(srv->lobby, c->session_idx);
        }
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "spectate failed", &insp);
            return;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (s && s->room_idx >= 0) {
            broadcast_room_state(srv, s->room_idx, now_ms);
        }
        return;
    }

    /* ---- queue.join ---- */
    if (type_eq(&insp, "queue.join")) {
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (!s) {
            send_err_json(srv, idx, "ERR.NOT_FOUND", "session not found", &insp);
            return;
        }
        ShMmJoinReq req;
        memset(&req, 0, sizeof(req));
        req.matchmaking_ver = 1u;
        req.enemy_hp_mul_x100 = 100u;
        req.enemy_atk_mul_x100 = 100u;

        int64_t mmv = 1;
        if (js_get_i64(payload, payload_len, "matchmakingVer", &mmv) && mmv > 0) {
            req.matchmaking_ver = (uint32_t)mmv;
        }
        char ver_s[SH_VERSION_STR_MAX];
        if (js_get_string(payload, payload_len, "version", ver_s, sizeof(ver_s)) && ver_s[0]) {
            req.version_hash = srv_fnv1a_32(ver_s, strlen(ver_s));
        }

        /* Parse difficulties array or single difficulty */
        const uint8_t *arr = NULL;
        size_t alen = 0u;
        if ((js_find_field(payload, payload_len, "difficulties", &arr, &alen) ||
             js_find_field(payload, payload_len, "diffs", &arr, &alen)) &&
            alen >= 2u && arr[0] == '[') {
            size_t pos = js_skip_ws(arr, alen, 1u);
            while (pos < alen && arr[pos] != ']' && req.diff_count < SH_DIFF_COUNT) {
                size_t ve = js_skip_value(arr, alen, pos);
                if (ve == SIZE_MAX) break;
                char ds[16];
                int64_t di = 0;
                uint8_t dval = SH_DIFF_NORMAL;
                if (js_unescape_string(arr + pos, ve - pos, ds, sizeof(ds)) &&
                    parse_difficulty_str(ds, &dval)) {
                    req.diffs[req.diff_count++] = dval;
                } else if (js_parse_i64(arr + pos, ve - pos, &di) && di >= 0 && di < SH_DIFF_COUNT) {
                    req.diffs[req.diff_count++] = (uint8_t)di;
                }
                pos = js_skip_ws(arr, alen, ve);
                if (pos < alen && arr[pos] == ',') pos = js_skip_ws(arr, alen, pos + 1u);
            }
        } else {
            char ds[16];
            uint8_t dval = SH_DIFF_NORMAL;
            if (js_get_string(payload, payload_len, "difficulty", ds, sizeof(ds)) &&
                parse_difficulty_str(ds, &dval)) {
                req.diffs[req.diff_count++] = dval;
            }
        }
        if (req.diff_count == 0u) {
            req.diffs[0] = SH_DIFF_NORMAL;
            req.diff_count = 1u;
        }

        /* Parse capacities array or single capacity */
        if ((js_find_field(payload, payload_len, "capacities", &arr, &alen) ||
             js_find_field(payload, payload_len, "caps", &arr, &alen)) &&
            alen >= 2u && arr[0] == '[') {
            size_t pos = js_skip_ws(arr, alen, 1u);
            while (pos < alen && arr[pos] != ']' && req.cap_count < SH_MM_MAX_CAPS) {
                size_t ve = js_skip_value(arr, alen, pos);
                if (ve == SIZE_MAX) break;
                int64_t cv = 0;
                if (js_parse_i64(arr + pos, ve - pos, &cv) && cv >= 1 && cv <= SH_LOBBY_MAX_SEATS) {
                    req.caps[req.cap_count++] = (uint8_t)cv;
                }
                pos = js_skip_ws(arr, alen, ve);
                if (pos < alen && arr[pos] == ',') pos = js_skip_ws(arr, alen, pos + 1u);
            }
        } else {
            int64_t cv = 0;
            if (js_get_i64(payload, payload_len, "capacity", &cv) && cv >= 1 && cv <= SH_LOBBY_MAX_SEATS) {
                req.caps[req.cap_count++] = (uint8_t)cv;
            }
        }
        if (req.cap_count == 0u) {
            req.caps[0] = SH_LOBBY_DEFAULT_CAPACITY;
            req.cap_count = 1u;
        }

        /* Parse rules mask */
        if (js_find_field(payload, payload_len, "rules", &arr, &alen) && alen >= 2u && arr[0] == '[') {
            size_t pos = js_skip_ws(arr, alen, 1u);
            while (pos < alen && arr[pos] != ']') {
                size_t ve = js_skip_value(arr, alen, pos);
                if (ve == SIZE_MAX) break;
                char rs[24];
                if (js_unescape_string(arr + pos, ve - pos, rs, sizeof(rs))) {
                    if (strcasecmp(rs, "standard") == 0)          req.rules_mask |= SH_RULE_STANDARD;
                    else if (strcasecmp(rs, "experimental") == 0) req.rules_mask |= SH_RULE_EXPERIMENTAL;
                    else if (strcasecmp(rs, "custom") == 0)       req.rules_mask |= SH_RULE_CUSTOM;
                }
                pos = js_skip_ws(arr, alen, ve);
                if (pos < alen && arr[pos] == ',') pos = js_skip_ws(arr, alen, pos + 1u);
            }
        }
        if (req.rules_mask == 0u) req.rules_mask = SH_RULE_STANDARD;

        const uint8_t *exp_v = NULL;
        size_t exp_vl = 0u;
        if (js_find_field(payload, payload_len, "experimental", &exp_v, &exp_vl) &&
            exp_vl >= 2u && exp_v[0] == '{') {
            parse_experimental_obj(exp_v, exp_vl, &req.exp_flags, NULL,
                                   &req.enemy_hp_mul_x100, &req.enemy_atk_mul_x100);
        }

        if (s->room_idx >= 0) {
            const ShRoom *r = sh_lobby_get_room(srv->lobby, s->room_idx);
            if (!r || r->host_session_idx != c->session_idx) {
                send_err_json(srv, idx, "ERR.NOT_HOST", "only host can queue room", &insp);
                return;
            }
            req.is_room_party = 1u;
            req.room_code_key = r->code_key;
            req.diffs[0] = r->difficulty;
            req.diff_count = 1u;
            req.caps[0] = r->capacity;
            req.cap_count = 1u;
            req.exp_flags = r->exp_flags;
            req.enemy_hp_mul_x100 = r->enemy_hp_mul_x100;
            req.enemy_atk_mul_x100 = r->enemy_atk_mul_x100;
            for (uint8_t i = 0; i < r->capacity; i++) {
                if (r->seats[i].occupied && !r->seats[i].is_bot && r->seats[i].session_idx >= 0) {
                    const ShSession *ms = sh_lobby_get_session(srv->lobby, r->seats[i].session_idx);
                    if (ms) {
                        req.member_session_ids[req.member_count] = ms->session_id;
                        req.member_addr_hashes[req.member_count] = ms->addr_hash;
                        req.member_count++;
                    }
                }
            }
        } else {
            req.member_count = 1u;
            req.member_session_ids[0] = s->session_id;
            req.member_addr_hashes[0] = s->addr_hash;
        }

        ShLobbyErr err = SH_LOBBY_OK;
        int32_t pidx = sh_mm_join(srv->mm, &req, now_ms, &err);
        if (pidx < 0) {
            send_err_json(srv, idx, lobby_err_code(err), "queue join failed", &insp);
            return;
        }

        const ShMmParty *p = sh_mm_get_party(srv->mm, pidx);
        if (p) {
            uint32_t pop = sh_mm_waiting_population(
                srv->mm, p->matchmaking_ver, p->version_hash, p->diffs[0], p->caps[0]);
            for (uint8_t mi = 0; mi < p->size; mi++) {
                int32_t msidx = sh_lobby_find_session_by_id(srv->lobby, p->member_session_ids[mi]);
                if (msidx < 0 || (uint32_t)msidx >= srv->session_map_cap) continue;
                int32_t mcidx = srv->session_to_conn[msidx];
                if (mcidx < 0 || !srv->conns[mcidx].active) continue;
                char resp[256];
                int n = snprintf(
                    resp, sizeof(resp),
                    "{\"t\":\"queue.joined\",\"partyId\":%u,\"ticketId\":%u,\"waiting\":%u,\"expiresAt\":%lld}",
                    p->party_id, p->member_ticket_ids[mi], pop, (long long)p->expires_at_ms);
                if (n > 0 && (size_t)n < sizeof(resp)) {
                    (void)conn_send_ws_frame(srv, mcidx, SH_WS_OP_TEXT, (const uint8_t *)resp, (size_t)n, false);
                }
            }
        }

        int32_t offers[16];
        uint32_t noffers = sh_mm_pump_pools(srv->mm, now_ms, offers, 16u);
        for (uint32_t i = 0; i < noffers; i++) {
            notify_mm_offer(srv, offers[i]);
        }
        return;
    }

    /* ---- queue.cancel ---- */
    if (type_eq(&insp, "queue.cancel")) {
        int64_t tid = 0;
        if (!js_get_i64(payload, payload_len, "ticketId", &tid) || tid <= 0) {
            int32_t pidx = sh_mm_find_party_by_session(srv->mm, c->session_id);
            const ShMmParty *p = (pidx >= 0) ? sh_mm_get_party(srv->mm, pidx) : NULL;
            if (p) {
                for (uint8_t mi = 0; mi < p->size; mi++) {
                    if (p->member_session_ids[mi] == c->session_id) {
                        tid = (int64_t)p->member_ticket_ids[mi];
                        break;
                    }
                }
            }
        }
        ShLobbyErr err = sh_mm_cancel(srv->mm, c->session_id, (uint32_t)tid, now_ms);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "queue cancel failed", &insp);
            return;
        }
        const char *msg = "{\"t\":\"queue.cancelled\",\"reason\":\"cancelled\"}";
        (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)msg, strlen(msg), false);
        return;
    }

    /* ---- queue.accept ---- */
    if (type_eq(&insp, "queue.accept")) {
        int64_t offer_id = 0;
        int64_t ticket_id = 0;
        if (!js_get_i64(payload, payload_len, "offerId", &offer_id) || offer_id <= 0) {
            send_err_json(srv, idx, "ERR.BAD_MSG", "missing offerId", &insp);
            return;
        }
        int32_t pidx = sh_mm_find_party_by_session(srv->mm, c->session_id);
        const ShMmParty *p = (pidx >= 0) ? sh_mm_get_party(srv->mm, pidx) : NULL;
        int32_t offer_idx = p ? p->offer_idx : -1;
        if (!js_get_i64(payload, payload_len, "ticketId", &ticket_id) || ticket_id <= 0) {
            if (p) {
                for (uint8_t mi = 0; mi < p->size; mi++) {
                    if (p->member_session_ids[mi] == c->session_id) {
                        ticket_id = (int64_t)p->member_ticket_ids[mi];
                        break;
                    }
                }
            }
        }

        bool all_accepted = false;
        ShLobbyErr err = sh_mm_accept(
            srv->mm, c->session_id, (uint32_t)ticket_id, (uint32_t)offer_id, now_ms, &all_accepted);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "queue accept failed", &insp);
            return;
        }

        char resp[192];
        int n = snprintf(
            resp, sizeof(resp),
            "{\"t\":\"queue.accepted\",\"offerId\":%u,\"allAccepted\":%s}",
            (unsigned)offer_id, all_accepted ? "true" : "false");
        if (n > 0 && (size_t)n < sizeof(resp)) {
            (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)resp, (size_t)n, false);
        }

        if (all_accepted && offer_idx >= 0) {
            const ShMmOffer *off = sh_mm_get_offer(srv->mm, offer_idx);
            if (off && off->active) {
                int32_t member_sidxs[SH_LOBBY_MAX_SEATS];
                uint32_t total = 0u;
                for (uint8_t pi = 0; pi < off->party_count; pi++) {
                    const ShMmParty *op = sh_mm_get_party(srv->mm, off->party_idxs[pi]);
                    if (!op) continue;
                    for (uint8_t mi = 0; mi < op->size && total < SH_LOBBY_MAX_SEATS; mi++) {
                        int32_t msidx = sh_lobby_find_session_by_id(srv->lobby, op->member_session_ids[mi]);
                        if (msidx >= 0) member_sidxs[total++] = msidx;
                    }
                }
                ShLobbyRoomCreateOpts opts;
                memset(&opts, 0, sizeof(opts));
                opts.mode = SH_ROOM_COOP;
                opts.difficulty = off->difficulty;
                opts.source = SH_SRC_MATCHMAKING;
                opts.capacity = off->required;
                opts.exp_flags = off->exp_flags;
                opts.enemy_hp_mul_x100 = off->enemy_hp_mul_x100;
                opts.enemy_atk_mul_x100 = off->enemy_atk_mul_x100;
                opts.version_hash = off->version_hash;

                ShLobbyErr cerr = SH_LOBBY_OK;
                int32_t room_idx = sh_lobby_create_matchmade_room(
                    srv->lobby, member_sidxs, total, &opts, now_ms, &cerr);
                (void)sh_mm_commit_offer(srv->mm, offer_idx);
                if (room_idx >= 0) {
                    broadcast_room_state(srv, room_idx, now_ms);
                }
            }
        }
        return;
    }

    send_err_json(srv, idx, "ERR.BAD_MSG", "unknown message type", &insp);
}

/* Lane delivery trampoline for sp.lanes1.* sockets */
typedef struct ShLaneCbCtx {
    ShServer *srv;
    int32_t   conn_idx;
    int64_t   now_ms;
} ShLaneCbCtx;

static void lane_deliver_trampoline(
    uint64_t seq, const uint8_t *payload, size_t payload_len, void *ctx)
{
    (void)seq;
    ShLaneCbCtx *lc = (ShLaneCbCtx *)ctx;
    if (!lc->srv->conns[lc->conn_idx].active) return;
    handle_ws_text(lc->srv, lc->conn_idx, payload, payload_len, lc->now_ms);
}

/* =========================================================================
 * Part 6: WebSocket & Cluster Link RX Frame Engine
 * ========================================================================= */

static void conn_process_ws(ShServer *srv, int32_t idx) {
    ShConn *c = &srv->conns[idx];
    size_t consumed = 0u;
    int64_t now_ms = srv_now_ms();

    while (c->active && consumed < c->rx_len) {
        ShWsFrame frame;
        ShWsStatus st = sh_ws_parse_frame(
            c->rx_buf + consumed, c->rx_len - consumed, srv->cfg.ws_max_payload, &frame);
        if (st == SH_WS_NEED_MORE) break;
        if (st == SH_WS_ERR_TOO_LARGE) {
            conn_send_ws_close(srv, idx, 1009u, "payload too large");
            conn_close(srv, idx);
            return;
        }
        if (st != SH_WS_OK) {
            conn_send_ws_close(srv, idx, 1002u, "protocol error");
            conn_close(srv, idx);
            return;
        }
        /* RFC 6455: client->server frames MUST be masked */
        if (!frame.masked) {
            conn_send_ws_close(srv, idx, 1002u, "unmasked frame");
            conn_close(srv, idx);
            return;
        }

        uint8_t *mut_payload = (uint8_t *)(c->rx_buf + consumed + frame.header_len);
        size_t plen = (size_t)frame.payload_len;
        sh_ws_mask_inplace(mut_payload, plen, frame.mask_key);

        consumed += frame.total_len;
        c->alive = true;
        srv->stats.rx_frames++;

        /* Control frames */
        if (frame.opcode == SH_WS_OP_PING) {
            (void)conn_send_ws_frame(srv, idx, SH_WS_OP_PONG, mut_payload, plen, false);
            continue;
        }
        if (frame.opcode == SH_WS_OP_PONG) {
            continue;
        }
        if (frame.opcode == SH_WS_OP_CLOSE) {
            uint16_t code = 1000u;
            if (plen >= 2u) {
                uint16_t cc = (uint16_t)(((uint16_t)mut_payload[0] << 8) | mut_payload[1]);
                if (cc >= 1000u && cc <= 4999u) code = cc;
            }
            conn_send_ws_close(srv, idx, code, NULL);
            conn_close(srv, idx);
            return;
        }

        /* Cluster link endpoint (/_cluster/link) */
        if (c->state == SH_CONN_CLUSTER) {
            if (frame.opcode != SH_WS_OP_BIN || !frame.fin) {
                conn_send_ws_close(srv, idx, 1003u, "cluster link requires binary");
                conn_close(srv, idx);
                return;
            }
            ShLinkDecoded dec;
            ShLinkFanoutTarget targets[256];
            ShLinkStatus lst = sh_link_decode(
                mut_payload, plen, SH_LINK_FROM_INGRESS, &dec, targets, 256u);
            if (lst != SH_LINK_OK) {
                conn_send_ws_close(srv, idx, 1002u, "bad cluster frame");
                conn_close(srv, idx);
                return;
            }
            if (srv->cfg.on_cluster_frame) {
                srv->cfg.on_cluster_frame(srv, c->conn_id, &dec, targets, srv->cfg.user_data);
            }
            continue;
        }

        /* Standard client WebSocket (/ws): strictly UTF-8 TEXT frames */
        if (frame.opcode == SH_WS_OP_BIN) {
            send_err_json(srv, idx, "ERR.BAD_MSG", "binary frames not allowed", NULL);
            continue;
        }

        const uint8_t *msg_ptr = NULL;
        size_t msg_len = 0u;

        if (frame.opcode == SH_WS_OP_TEXT) {
            if (c->frag_active) {
                conn_send_ws_close(srv, idx, 1002u, "unexpected text during fragment");
                conn_close(srv, idx);
                return;
            }
            if (frame.fin) {
                msg_ptr = mut_payload;
                msg_len = plen;
            } else {
                if (plen > srv->cfg.ws_max_payload) {
                    conn_send_ws_close(srv, idx, 1009u, "fragment too large");
                    conn_close(srv, idx);
                    return;
                }
                if (c->frag_cap < plen) {
                    size_t ncap = (plen < 4096u) ? 4096u : plen;
                    uint8_t *nb = (uint8_t *)realloc(c->frag_buf, ncap);
                    if (!nb) {
                        conn_close(srv, idx);
                        return;
                    }
                    c->frag_buf = nb;
                    c->frag_cap = ncap;
                }
                if (plen > 0u) memcpy(c->frag_buf, mut_payload, plen);
                c->frag_len = plen;
                c->frag_active = true;
                continue;
            }
        } else if (frame.opcode == SH_WS_OP_CONT) {
            if (!c->frag_active) {
                conn_send_ws_close(srv, idx, 1002u, "unexpected continuation");
                conn_close(srv, idx);
                return;
            }
            if (c->frag_len + plen > srv->cfg.ws_max_payload) {
                conn_send_ws_close(srv, idx, 1009u, "fragment too large");
                conn_close(srv, idx);
                return;
            }
            if (c->frag_len + plen > c->frag_cap) {
                size_t ncap = c->frag_cap ? c->frag_cap * 2u : 4096u;
                while (ncap < c->frag_len + plen) ncap *= 2u;
                if (ncap > srv->cfg.ws_max_payload) ncap = srv->cfg.ws_max_payload;
                uint8_t *nb = (uint8_t *)realloc(c->frag_buf, ncap);
                if (!nb) {
                    conn_close(srv, idx);
                    return;
                }
                c->frag_buf = nb;
                c->frag_cap = ncap;
            }
            if (plen > 0u) memcpy(c->frag_buf + c->frag_len, mut_payload, plen);
            c->frag_len += plen;
            if (!frame.fin) continue;
            msg_ptr = c->frag_buf;
            msg_len = c->frag_len;
            c->frag_active = false;
            c->frag_len = 0u;
        } else {
            conn_send_ws_close(srv, idx, 1002u, "unsupported opcode");
            conn_close(srv, idx);
            return;
        }

        if (!sh_utf8_valid(msg_ptr, msg_len)) {
            send_err_json(srv, idx, "ERR.BAD_MSG", "invalid utf-8", NULL);
            conn_send_ws_close(srv, idx, 1007u, "invalid utf-8");
            conn_close(srv, idx);
            return;
        }

        if (c->use_lanes) {
            ShLaneCbCtx lc = { .srv = srv, .conn_idx = idx, .now_ms = now_ms };
            ShLaneStatus lst = sh_lane_rx(
                &c->lanes, 0, msg_ptr, msg_len, (uint64_t)now_ms, lane_deliver_trampoline, &lc);
            if (lst != SH_LANE_OK && c->active) {
                send_err_json(srv, idx, "ERR.BAD_MSG", "bad lane frame", NULL);
            }
        } else {
            handle_ws_text(srv, idx, msg_ptr, msg_len, now_ms);
        }
    }

    if (c->active && consumed > 0u) {
        size_t rem = c->rx_len - consumed;
        if (rem > 0u) {
            memmove(c->rx_buf, c->rx_buf + consumed, rem);
        }
        c->rx_len = rem;
    }
}

/* =========================================================================
 * Part 7: HTTP/1.1 Parser, WebSocket Upgrade & Zero-Copy Static File Server
 * ========================================================================= */

static bool header_has_token_ci(const char *val, size_t vlen, const char *tok) {
    size_t tlen = strlen(tok);
    size_t i = 0u;
    while (i < vlen) {
        while (i < vlen && (val[i] == ' ' || val[i] == '\t' || val[i] == ',')) i++;
        size_t s = i;
        while (i < vlen && val[i] != ',' && val[i] != ' ' && val[i] != '\t') i++;
        if (i - s == tlen && strncasecmp(val + s, tok, tlen) == 0) return true;
    }
    return false;
}

static bool negotiate_ws_subprotocol(
    const char *hdr, size_t hlen, char *out, size_t out_cap, bool *out_use_lanes)
{
    *out_use_lanes = false;
    out[0] = '\0';
    if (!hdr || hlen == 0u) return false;

    bool found_plain = false;
    size_t i = 0u;
    while (i < hlen) {
        while (i < hlen && (hdr[i] == ' ' || hdr[i] == '\t' || hdr[i] == ',')) i++;
        size_t s = i;
        while (i < hlen && hdr[i] != ',') i++;
        size_t e = i;
        while (e > s && (hdr[e - 1u] == ' ' || hdr[e - 1u] == '\t')) e--;
        size_t n = e - s;
        if (n == 0u) continue;
        if (n > 10u && n < out_cap && memcmp(hdr + s, "sp.lanes1.", 10u) == 0) {
            memcpy(out, hdr + s, n);
            out[n] = '\0';
            *out_use_lanes = true;
            return true;
        }
        if (n == 8u && memcmp(hdr + s, "sp.plain", 8u) == 0) {
            found_plain = true;
        }
    }
    if (found_plain && out_cap >= 9u) {
        memcpy(out, "sp.plain", 9u);
        return true;
    }
    return false;
}

static const char *mime_for_path(const char *path) {
    const char *dot = strrchr(path, '.');
    if (!dot) return "application/octet-stream";
    if (strcasecmp(dot, ".html") == 0 || strcasecmp(dot, ".htm") == 0) return "text/html; charset=utf-8";
    if (strcasecmp(dot, ".js") == 0 || strcasecmp(dot, ".mjs") == 0)   return "application/javascript; charset=utf-8";
    if (strcasecmp(dot, ".css") == 0)  return "text/css; charset=utf-8";
    if (strcasecmp(dot, ".wasm") == 0) return "application/wasm";
    if (strcasecmp(dot, ".json") == 0) return "application/json; charset=utf-8";
    if (strcasecmp(dot, ".png") == 0)  return "image/png";
    if (strcasecmp(dot, ".webp") == 0) return "image/webp";
    if (strcasecmp(dot, ".svg") == 0)  return "image/svg+xml";
    if (strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0) return "image/jpeg";
    if (strcasecmp(dot, ".ico") == 0)  return "image/x-icon";
    if (strcasecmp(dot, ".txt") == 0)  return "text/plain; charset=utf-8";
    return "application/octet-stream";
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool sanitize_url_path(const char *raw, size_t rlen, char *out, size_t out_cap) {
    if (!raw || rlen == 0u || raw[0] != '/' || out_cap < 16u) return false;
    size_t o = 0u;
    for (size_t i = 0u; i < rlen; i++) {
        char ch = raw[i];
        if (ch == '?') break;
        if (ch == '%') {
            if (i + 2u >= rlen) return false;
            int hi = hex_val(raw[i + 1u]);
            int lo = hex_val(raw[i + 2u]);
            if (hi < 0 || lo < 0) return false;
            ch = (char)((hi << 4) | lo);
            i += 2u;
        }
        if ((unsigned char)ch < 0x20u || ch == '\\') return false;
        if (o + 1u >= out_cap) return false;
        out[o++] = ch;
    }
    out[o] = '\0';

    /* Reject any ".." path segment */
    const char *p = out;
    while (*p) {
        while (*p == '/') p++;
        const char *seg = p;
        while (*p && *p != '/') p++;
        size_t slen = (size_t)(p - seg);
        if (slen == 2u && seg[0] == '.' && seg[1] == '.') return false;
    }
    if (o == 1u && out[0] == '/') {
        snprintf(out, out_cap, "/index.html");
    }
    return true;
}

static void send_http_response(
    ShServer *srv, int32_t idx, int status, const char *status_text,
    const char *content_type, const char *body, size_t body_len, bool close_conn)
{
    ShConn *c = &srv->conns[idx];
    char hdr[512];
    int hlen = snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Connection: %s\r\n"
        "\r\n",
        status, status_text, content_type, body_len,
        close_conn ? "close" : "keep-alive");
    if (hlen <= 0 || (size_t)hlen >= sizeof(hdr)) {
        conn_close(srv, idx);
        return;
    }
    c->close_after_tx = close_conn;
    if (!tx_ring_append(srv, c, (const uint8_t *)hdr, (size_t)hlen)) {
        conn_close(srv, idx);
        return;
    }
    if (body && body_len > 0u) {
        if (!tx_ring_append(srv, c, (const uint8_t *)body, body_len)) {
            conn_close(srv, idx);
            return;
        }
    }
    (void)conn_flush_tx(srv, idx);
}

static void handle_static_file(
    ShServer *srv, int32_t idx, const char *path, size_t path_len, bool is_head, bool close_conn)
{
    if (!srv->has_public_root) {
        const char *nf = "{\"error\":\"not found\"}";
        send_http_response(srv, idx, 404, "Not Found", "application/json", nf, strlen(nf), close_conn);
        return;
    }

    char clean[PATH_MAX];
    if (!sanitize_url_path(path, path_len, clean, sizeof(clean))) {
        const char *fb = "{\"error\":\"forbidden\"}";
        send_http_response(srv, idx, 403, "Forbidden", "application/json", fb, strlen(fb), close_conn);
        return;
    }

    char candidate[PATH_MAX];
    int cn = snprintf(candidate, sizeof(candidate), "%s%s", srv->public_root, clean);
    if (cn <= 0 || (size_t)cn >= sizeof(candidate)) {
        const char *fb = "{\"error\":\"forbidden\"}";
        send_http_response(srv, idx, 403, "Forbidden", "application/json", fb, strlen(fb), close_conn);
        return;
    }

    char resolved[PATH_MAX];
    if (!realpath(candidate, resolved)) {
        const char *nf = "{\"error\":\"not found\"}";
        send_http_response(srv, idx, 404, "Not Found", "application/json", nf, strlen(nf), close_conn);
        return;
    }
    if (strncmp(resolved, srv->public_root, srv->public_root_len) != 0 ||
        (resolved[srv->public_root_len] != '/' && resolved[srv->public_root_len] != '\0')) {
        const char *fb = "{\"error\":\"forbidden\"}";
        send_http_response(srv, idx, 403, "Forbidden", "application/json", fb, strlen(fb), close_conn);
        return;
    }

    int fd = open(resolved, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        const char *nf = "{\"error\":\"not found\"}";
        send_http_response(srv, idx, 404, "Not Found", "application/json", nf, strlen(nf), close_conn);
        return;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        const char *nf = "{\"error\":\"not found\"}";
        send_http_response(srv, idx, 404, "Not Found", "application/json", nf, strlen(nf), close_conn);
        return;
    }

    ShConn *c = &srv->conns[idx];
    const char *mime = mime_for_path(resolved);
    size_t fsize = (size_t)st.st_size;

    char hdr[512];
    int hlen = snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "Connection: %s\r\n"
        "\r\n",
        mime, fsize, close_conn ? "close" : "keep-alive");
    if (hlen <= 0 || (size_t)hlen >= sizeof(hdr)) {
        close(fd);
        conn_close(srv, idx);
        return;
    }

    c->close_after_tx = close_conn;
    if (!is_head && fsize > 0u) {
        fd_set_cork(c, true);
        c->static_fd = fd;
        c->static_offset = 0;
        c->static_remaining = fsize;
    } else {
        close(fd);
        srv->stats.static_files_served++;
    }

    if (!tx_ring_append(srv, c, (const uint8_t *)hdr, (size_t)hlen)) {
        conn_close(srv, idx);
        return;
    }
    (void)conn_flush_tx(srv, idx);
}

static void conn_process_http(ShServer *srv, int32_t idx) {
    ShConn *c = &srv->conns[idx];
    if (!c->active) return;

    /* Find end of HTTP headers "\r\n\r\n" */
    const uint8_t *end = NULL;
    if (c->rx_len >= 4u) {
        for (size_t i = 0u; i + 3u < c->rx_len; i++) {
            if (c->rx_buf[i] == '\r' && c->rx_buf[i + 1u] == '\n' &&
                c->rx_buf[i + 2u] == '\r' && c->rx_buf[i + 3u] == '\n') {
                end = c->rx_buf + i + 4u;
                break;
            }
        }
    }
    if (!end) {
        if (c->rx_len >= SH_SERVER_HTTP_MAX_HEADER) {
            const char *msg = "Header Too Large\n";
            send_http_response(srv, idx, 431, "Request Header Fields Too Large",
                               "text/plain", msg, strlen(msg), true);
        }
        return;
    }

    size_t hdr_total = (size_t)(end - c->rx_buf);
    const char *req = (const char *)c->rx_buf;

    /* Parse request line: METHOD SP TARGET SP VERSION CRLF */
    const char *rl_end = strstr(req, "\r\n");
    if (!rl_end || (size_t)(rl_end - req) >= hdr_total) {
        send_http_response(srv, idx, 400, "Bad Request", "text/plain", "Bad Request", 11u, true);
        return;
    }
    const char *sp1 = (const char *)memchr(req, ' ', (size_t)(rl_end - req));
    if (!sp1) {
        send_http_response(srv, idx, 400, "Bad Request", "text/plain", "Bad Request", 11u, true);
        return;
    }
    const char *sp2 = (const char *)memchr(sp1 + 1, ' ', (size_t)(rl_end - (sp1 + 1)));
    if (!sp2) {
        send_http_response(srv, idx, 400, "Bad Request", "text/plain", "Bad Request", 11u, true);
        return;
    }

    const char *method = req;
    size_t method_len = (size_t)(sp1 - req);
    const char *target = sp1 + 1;
    size_t target_len = (size_t)(sp2 - target);
    const char *ver = sp2 + 1;
    size_t ver_len = (size_t)(rl_end - ver);

    bool is_get  = (method_len == 3u && memcmp(method, "GET", 3u) == 0);
    bool is_head = (method_len == 4u && memcmp(method, "HEAD", 4u) == 0);
    if (!is_get && !is_head) {
        send_http_response(srv, idx, 405, "Method Not Allowed", "text/plain",
                           "Method Not Allowed", 18u, true);
        return;
    }

    /* Extract path without query string */
    size_t path_len = target_len;
    const char *qmark = (const char *)memchr(target, '?', target_len);
    if (qmark) path_len = (size_t)(qmark - target);

    /* Parse headers */
    bool has_upgrade_ws = false;
    bool has_conn_upgrade = false;
    bool conn_close_hdr = (ver_len >= 8u && memcmp(ver, "HTTP/1.0", 8u) == 0);
    const char *ws_key = NULL;
    size_t ws_key_len = 0u;
    const char *ws_ver = NULL;
    size_t ws_ver_len = 0u;
    const char *ws_proto = NULL;
    size_t ws_proto_len = 0u;

    const char *line = rl_end + 2;
    const char *hdr_end = (const char *)end - 2;
    while (line < hdr_end) {
        const char *next = strstr(line, "\r\n");
        if (!next || next > hdr_end) break;
        const char *colon = (const char *)memchr(line, ':', (size_t)(next - line));
        if (colon) {
            size_t klen = (size_t)(colon - line);
            const char *val = colon + 1;
            while (val < next && (*val == ' ' || *val == '\t')) val++;
            const char *vend = next;
            while (vend > val && (vend[-1] == ' ' || vend[-1] == '\t')) vend--;
            size_t vlen = (size_t)(vend - val);

            if (klen == 7u && strncasecmp(line, "Upgrade", 7u) == 0) {
                if (header_has_token_ci(val, vlen, "websocket")) has_upgrade_ws = true;
            } else if (klen == 10u && strncasecmp(line, "Connection", 10u) == 0) {
                if (header_has_token_ci(val, vlen, "upgrade")) has_conn_upgrade = true;
                if (header_has_token_ci(val, vlen, "close"))   conn_close_hdr = true;
            } else if (klen == 17u && strncasecmp(line, "Sec-WebSocket-Key", 17u) == 0) {
                ws_key = val;
                ws_key_len = vlen;
            } else if (klen == 21u && strncasecmp(line, "Sec-WebSocket-Version", 21u) == 0) {
                ws_ver = val;
                ws_ver_len = vlen;
            } else if (klen == 22u && strncasecmp(line, "Sec-WebSocket-Protocol", 22u) == 0) {
                ws_proto = val;
                ws_proto_len = vlen;
            }
        }
        line = next + 2;
    }

    srv->stats.http_requests++;

    /* ---- WebSocket upgrade: /ws or /_cluster/link ---- */
    bool is_ws_path = (path_len == 3u && memcmp(target, "/ws", 3u) == 0);
    bool is_cluster_path = (path_len == 14u && memcmp(target, "/_cluster/link", 14u) == 0);

    if (is_ws_path || is_cluster_path) {
        bool ver_ok = (ws_ver && ws_ver_len == 2u && memcmp(ws_ver, "13", 2u) == 0);
        char accept_key[29];
        if (!is_get || !has_upgrade_ws || !has_conn_upgrade || !ver_ok ||
            !sh_ws_compute_accept(ws_key, ws_key_len, accept_key)) {
            const char *bad = "Invalid WebSocket Upgrade\n";
            send_http_response(srv, idx, 400, "Bad Request", "text/plain", bad, strlen(bad), true);
            return;
        }

        bool use_lanes = false;
        char sel_proto[SH_SERVER_SUBPROTO_MAX];
        bool has_sel_proto = negotiate_ws_subprotocol(
            ws_proto, ws_proto_len, sel_proto, sizeof(sel_proto), &use_lanes);

        char resp[512];
        int rlen = 0;
        if (has_sel_proto) {
            rlen = snprintf(
                resp, sizeof(resp),
                "HTTP/1.1 101 Switching Protocols\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                "Sec-WebSocket-Accept: %s\r\n"
                "Sec-WebSocket-Protocol: %s\r\n"
                "\r\n",
                accept_key, sel_proto);
        } else {
            rlen = snprintf(
                resp, sizeof(resp),
                "HTTP/1.1 101 Switching Protocols\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                "Sec-WebSocket-Accept: %s\r\n"
                "\r\n",
                accept_key);
        }
        if (rlen <= 0 || (size_t)rlen >= sizeof(resp)) {
            conn_close(srv, idx);
            return;
        }

        /* Consume HTTP header bytes, preserving any pipelined WS bytes */
        size_t rem = c->rx_len - hdr_total;
        if (rem > 0u) memmove(c->rx_buf, c->rx_buf + hdr_total, rem);
        c->rx_len = rem;

        c->state = is_cluster_path ? SH_CONN_CLUSTER : SH_CONN_WS;
        c->alive = true;
        c->close_after_tx = false;
        if (has_sel_proto) {
            snprintf(c->subprotocol, sizeof(c->subprotocol), "%s", sel_proto);
        }
        int64_t now_ms = srv_now_ms();
        sh_ratelimit_init(&c->rl, (uint64_t)now_ms,
                          srv->cfg.has_rate_limit_cfg ? &srv->cfg.rate_limit_cfg : NULL);

        if (is_ws_path && use_lanes) {
            c->use_lanes = true;
            sh_lane_bundle_init(&c->lanes);
            (void)sh_lane_add(&c->lanes, 0, (uint64_t)now_ms);
        }

        if (is_cluster_path) srv->stats.cluster_conns++;
        else srv->stats.ws_conns++;

        hb_wheel_add(srv, idx);

        if (!conn_send_raw(srv, idx, (const uint8_t *)resp, (size_t)rlen)) {
            return;
        }
        if (c->active && c->rx_len > 0u) {
            conn_process_ws(srv, idx);
        }
        return;
    }

    /* Consume HTTP header bytes for non-upgrade requests */
    char saved_path[PATH_MAX];
    size_t copy_plen = path_len < (sizeof(saved_path) - 1u) ? path_len : (sizeof(saved_path) - 1u);
    memcpy(saved_path, target, copy_plen);
    saved_path[copy_plen] = '\0';

    size_t rem = c->rx_len - hdr_total;
    if (rem > 0u) memmove(c->rx_buf, c->rx_buf + hdr_total, rem);
    c->rx_len = rem;

    /* ---- GET /healthz ---- */
    if (copy_plen == 8u && memcmp(saved_path, "/healthz", 8u) == 0) {
        ShServerStats st;
        sh_server_get_stats(srv, &st);
        char body[256];
        int n = snprintf(
            body, sizeof(body),
            "{\"ok\":true,\"online\":%u,\"rooms\":%u,\"activeConns\":%u,\"uptimeMs\":%lld}",
            st.online, st.rooms, st.active_conns, (long long)st.uptime_ms);
        send_http_response(srv, idx, 200, "OK", "application/json",
                           is_head ? NULL : body, (size_t)n, conn_close_hdr);
        return;
    }

    /* ---- GET /metrics ---- */
    if (copy_plen == 8u && memcmp(saved_path, "/metrics", 8u) == 0) {
        ShServerStats st;
        sh_server_get_stats(srv, &st);
        char body[1024];
        int n = snprintf(
            body, sizeof(body),
            "{\"online\":%u,\"rooms\":%u,\"listedRooms\":%u,\"queueEntries\":%u,"
            "\"activeConns\":%u,\"wsConns\":%u,\"clusterConns\":%u,"
            "\"rx_frames\":%llu,\"tx_frames\":%llu,\"rx_bytes\":%llu,\"tx_bytes\":%llu,"
            "\"dropped_snaps\":%llu,\"rate_drops\":%llu,\"abuse_closes\":%llu,"
            "\"backpressure_closes\":%llu,\"heartbeat_closes\":%llu,"
            "\"http_requests\":%llu,\"static_files_served\":%llu,"
            "\"rss_kb\":%llu,\"uptime_ms\":%lld}",
            st.online, st.rooms, st.listed_rooms, st.queue_entries,
            st.active_conns, st.ws_conns, st.cluster_conns,
            (unsigned long long)st.rx_frames, (unsigned long long)st.tx_frames,
            (unsigned long long)st.rx_bytes, (unsigned long long)st.tx_bytes,
            (unsigned long long)st.dropped_snaps, (unsigned long long)st.rate_drops,
            (unsigned long long)st.abuse_closes, (unsigned long long)st.backpressure_closes,
            (unsigned long long)st.heartbeat_closes, (unsigned long long)st.http_requests,
            (unsigned long long)st.static_files_served, (unsigned long long)st.rss_kb,
            (long long)st.uptime_ms);
        send_http_response(srv, idx, 200, "OK", "application/json",
                           is_head ? NULL : body, (size_t)n, conn_close_hdr);
        return;
    }

    /* ---- Zero-copy static file server ---- */
    handle_static_file(srv, idx, saved_path, copy_plen, is_head, conn_close_hdr);
}

/* =========================================================================
 * Part 8: Non-Blocking Accept, RX Loop & 1 Hz Periodic Timers
 * ========================================================================= */

static bool rx_buf_ensure(ShServer *srv, ShConn *c, size_t min_free) {
    if (c->rx_cap - c->rx_len >= min_free) return true;
    size_t max_rx = srv->cfg.ws_max_payload + 32u;
    if (max_rx < SH_SRV_RX_SLAB_BYTES) max_rx = SH_SRV_RX_SLAB_BYTES;
    if (c->rx_cap >= max_rx) return false;
    size_t ncap = c->rx_cap ? c->rx_cap * 2u : SH_SRV_RX_SLAB_BYTES;
    while (ncap - c->rx_len < min_free && ncap < max_rx) ncap *= 2u;
    if (ncap > max_rx) ncap = max_rx;

    uint8_t *nb = (uint8_t *)malloc(ncap);
    if (!nb) return false;
    if (c->rx_len > 0u) memcpy(nb, c->rx_buf, c->rx_len);
    if (c->rx_heap) free(c->rx_buf);
    else if (c->rx_buf) slab_free(&srv->rx_slab, c->rx_buf);
    c->rx_buf = nb;
    c->rx_cap = ncap;
    c->rx_heap = true;
    return true;
}

static void conn_handle_read(ShServer *srv, int32_t idx) {
    ShConn *c = &srv->conns[idx];
    while (c->active) {
        if (c->rx_cap - c->rx_len < 1024u) {
            if (!rx_buf_ensure(srv, c, 2048u)) {
                if (c->rx_len == c->rx_cap) {
                    conn_close(srv, idx);
                    return;
                }
            }
        }
        size_t avail = c->rx_cap - c->rx_len;
        if (avail == 0u) break;

        ssize_t n = read(c->fd, c->rx_buf + c->rx_len, avail);
        if (n > 0) {
            c->rx_len += (size_t)n;
            srv->stats.rx_bytes += (size_t)n;
            if (c->state == SH_CONN_HTTP) {
                conn_process_http(srv, idx);
            } else if (c->state == SH_CONN_WS || c->state == SH_CONN_CLUSTER) {
                conn_process_ws(srv, idx);
            }
        } else if (n == 0) {
            conn_close(srv, idx);
            return;
        } else if (errno == EINTR) {
            continue;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            break;
        } else {
            conn_close(srv, idx);
            return;
        }
    }
}

static void srv_accept_all(ShServer *srv) {
    for (;;) {
        struct sockaddr_in peer;
        socklen_t plen = sizeof(peer);
        int fd = accept4(srv->listen_fd, (struct sockaddr *)&peer, &plen,
                         SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            break;
        }

        if (srv->conn_free_top == 0u || !fd_map_ensure(srv, fd)) {
            close(fd);
            continue;
        }

        int one = 1;
        (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

        int32_t idx = srv->conn_free[--srv->conn_free_top];
        ShConn *c = &srv->conns[idx];
        memset(c, 0, sizeof(*c));
        c->fd = fd;
        c->conn_id = (uint32_t)idx + 1u;
        c->state = SH_CONN_HTTP;
        c->active = true;
        c->alive = true;
        c->static_fd = -1;
        c->hb_slice = -1;
        c->hb_prev = -1;
        c->hb_next = -1;
        c->session_idx = -1;
        c->addr_hash = srv_hash_u32(peer.sin_addr.s_addr);

        c->rx_buf = slab_alloc(&srv->rx_slab);
        c->rx_cap = c->rx_buf ? SH_SRV_RX_SLAB_BYTES : 0u;
        c->tx_buf = slab_alloc(&srv->tx_slab);
        c->tx_cap = c->tx_buf ? SH_SRV_TX_SLAB_BYTES : 0u;

        if (!c->rx_buf || !c->tx_buf) {
            if (c->rx_buf) slab_free(&srv->rx_slab, c->rx_buf);
            if (c->tx_buf) slab_free(&srv->tx_slab, c->tx_buf);
            c->rx_buf = NULL;
            c->tx_buf = NULL;
            c->active = false;
            c->fd = -1;
            srv->conn_free[srv->conn_free_top++] = idx;
            close(fd);
            continue;
        }

        struct epoll_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.events = EPOLLIN | EPOLLRDHUP | EPOLLERR | EPOLLHUP;
        ev.data.fd = fd;
        if (epoll_ctl(srv->epoll_fd, EPOLL_CTL_ADD, fd, &ev) != 0) {
            slab_free(&srv->rx_slab, c->rx_buf);
            slab_free(&srv->tx_slab, c->tx_buf);
            c->rx_buf = NULL;
            c->tx_buf = NULL;
            c->active = false;
            c->fd = -1;
            srv->conn_free[srv->conn_free_top++] = idx;
            close(fd);
            continue;
        }

        srv->fd_to_conn[fd] = idx;
        srv->stats.active_conns++;
        srv->stats.total_accepted++;
    }
}

static void srv_on_timer_tick(ShServer *srv) {
    uint64_t expirations = 0;
    while (read(srv->timer_fd, &expirations, sizeof(expirations)) > 0) {}

    int64_t now_ms = srv_now_ms();

    /* 1. 30-slice round-robin heartbeat wheel: ping 1/30th of active WS sockets per tick */
    uint32_t slice = srv->hb_cursor;
    srv->hb_cursor = (srv->hb_cursor + 1u) % srv->hb_slices;
    int32_t cur = srv->hb_heads[slice];
    while (cur >= 0) {
        int32_t next = srv->conns[cur].hb_next;
        ShConn *c = &srv->conns[cur];
        if (!c->alive) {
            srv->stats.heartbeat_closes++;
            conn_send_ws_close(srv, cur, 1001u, "heartbeat timeout");
            conn_close(srv, cur);
        } else {
            c->alive = false;
            uint8_t ts_bytes[8];
            uint64_t u = (uint64_t)now_ms;
            for (int b = 0; b < 8; b++) ts_bytes[b] = (uint8_t)((u >> ((7 - b) * 8)) & 0xFFu);
            (void)conn_send_ws_frame(srv, cur, SH_WS_OP_PING, ts_bytes, 8u, false);
        }
        cur = next;
    }

    /* 2. 1 Hz Lobby grace expiry & matchmaker sweep */
    ShLobbyExpireEvent expired[64];
    uint32_t nexp = sh_lobby_sweep_expired(srv->lobby, now_ms, expired, 64u);
    for (uint32_t i = 0; i < nexp; i++) {
        if (!expired[i].room_disposed && expired[i].room_idx >= 0) {
            broadcast_room_state(srv, expired[i].room_idx, now_ms);
        }
    }
    (void)sh_mm_sweep(srv->mm, now_ms);

    /* 3. 1 Hz Presence slice broadcast (single-buffer encoded once) */
    int32_t sidxs[SH_PRESENCE_SLICE];
    uint32_t nslice = sh_lobby_collect_presence_slice(
        srv->lobby, now_ms, SH_PRESENCE_LOBBY_ONLY | SH_PRESENCE_MATCH_DUE,
        &srv->presence_cursor, sidxs, SH_PRESENCE_SLICE);
    if (nslice == 0u && srv->presence_cursor > 0u) {
        srv->presence_cursor = 0u;
    }
    if (nslice > 0u) {
        char pbuf[256];
        int32_t plen = sh_lobby_emit_presence_json(
            srv->lobby, sh_lobby_presence_seq(srv->lobby), now_ms, pbuf, sizeof(pbuf));
        if (plen > 0) {
            uint32_t cids[SH_PRESENCE_SLICE];
            uint32_t ncid = 0u;
            for (uint32_t i = 0; i < nslice; i++) {
                int32_t si = sidxs[i];
                if (si >= 0 && (uint32_t)si < srv->session_map_cap) {
                    int32_t ci = srv->session_to_conn[si];
                    if (ci >= 0 && srv->conns[ci].active && srv->conns[ci].state == SH_CONN_WS) {
                        cids[ncid++] = srv->conns[ci].conn_id;
                    }
                }
            }
            if (ncid > 0u) {
                (void)sh_server_broadcast_text(srv, cids, ncid, pbuf, (size_t)plen, false);
            }
        }
    }
}

/* =========================================================================
 * Part 9: Public ShServer API
 * ========================================================================= */

SH_API void sh_server_config_default(ShServerConfig *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->port = SH_SERVER_DEFAULT_PORT;
    cfg->max_conns = SH_SERVER_DEFAULT_MAX_CONNS;
    cfg->ws_max_payload = SH_SERVER_WS_MAX_PAYLOAD;
    cfg->snap_drop_bytes = SH_SERVER_SNAP_DROP_BYTES;
    cfg->hard_buffer_bytes = SH_SERVER_HARD_BUFFER_BYTES;
    cfg->heartbeat_slices = SH_SERVER_HEARTBEAT_SLICES;
    cfg->heartbeat_tick_ms = SH_SERVER_HEARTBEAT_TICK_MS;
    cfg->reuse_port = true;
}

SH_API ShServer *sh_server_create(const ShServerConfig *cfg) {
    ShServer *srv = (ShServer *)calloc(1, sizeof(ShServer));
    if (!srv) return NULL;

    sh_server_config_default(&srv->cfg);
    if (cfg) {
        srv->cfg = *cfg;
        if (srv->cfg.max_conns == 0u)         srv->cfg.max_conns = SH_SERVER_DEFAULT_MAX_CONNS;
        if (srv->cfg.ws_max_payload == 0u)    srv->cfg.ws_max_payload = SH_SERVER_WS_MAX_PAYLOAD;
        if (srv->cfg.snap_drop_bytes == 0u)   srv->cfg.snap_drop_bytes = SH_SERVER_SNAP_DROP_BYTES;
        if (srv->cfg.hard_buffer_bytes == 0u) srv->cfg.hard_buffer_bytes = SH_SERVER_HARD_BUFFER_BYTES;
        if (srv->cfg.heartbeat_slices == 0u)  srv->cfg.heartbeat_slices = SH_SERVER_HEARTBEAT_SLICES;
        if (srv->cfg.heartbeat_tick_ms == 0u) srv->cfg.heartbeat_tick_ms = SH_SERVER_HEARTBEAT_TICK_MS;
    }

    srv->listen_fd = -1;
    srv->epoll_fd = -1;
    srv->timer_fd = -1;
    srv->wakeup_fd = -1;
    srv->started_mono_ms = srv_mono_ms();
    atomic_init(&srv->stop_flag, false);

    if (srv->cfg.public_dir && srv->cfg.public_dir[0]) {
        if (realpath(srv->cfg.public_dir, srv->public_root)) {
            srv->public_root_len = strlen(srv->public_root);
            while (srv->public_root_len > 1u && srv->public_root[srv->public_root_len - 1u] == '/') {
                srv->public_root[--srv->public_root_len] = '\0';
            }
            srv->has_public_root = true;
        }
    }

    srv->max_conns = srv->cfg.max_conns;
    srv->hb_slices = srv->cfg.heartbeat_slices;

    srv->conns = (ShConn *)calloc(srv->max_conns, sizeof(ShConn));
    srv->conn_free = (int32_t *)malloc(srv->max_conns * sizeof(int32_t));
    srv->hb_heads = (int32_t *)malloc(srv->hb_slices * sizeof(int32_t));
    srv->bcast_cap = SH_SRV_BROADCAST_INIT_CAP;
    srv->bcast_buf = (uint8_t *)malloc(srv->bcast_cap);
    srv->json_tmp_cap = SH_SRV_JSON_TMP_CAP;
    srv->json_tmp = (char *)malloc(srv->json_tmp_cap);

    if (!srv->conns || !srv->conn_free || !srv->hb_heads || !srv->bcast_buf || !srv->json_tmp) {
        sh_server_destroy(srv);
        return NULL;
    }

    for (uint32_t i = 0; i < srv->max_conns; i++) {
        srv->conns[i].fd = -1;
        srv->conns[i].static_fd = -1;
        srv->conns[i].hb_slice = -1;
        srv->conns[i].hb_prev = -1;
        srv->conns[i].hb_next = -1;
        srv->conns[i].session_idx = -1;
        srv->conn_free[i] = (int32_t)(srv->max_conns - 1u - i);
    }
    srv->conn_free_top = srv->max_conns;

    for (uint32_t i = 0; i < srv->hb_slices; i++) {
        srv->hb_heads[i] = -1;
    }

    slab_init(&srv->rx_slab, SH_SRV_RX_SLAB_BYTES);
    slab_init(&srv->tx_slab, SH_SRV_TX_SLAB_BYTES);

    if (!fd_map_ensure(srv, 1024) || !session_map_ensure(srv, 256)) {
        sh_server_destroy(srv);
        return NULL;
    }

    srv->lobby = sh_lobby_create(256u, 64u);
    srv->mm = sh_mm_create(srv->cfg.has_mm_cfg ? &srv->cfg.mm_cfg : NULL);
    srv->delta = sh_delta_create(256u);
    if (!srv->lobby || !srv->mm || !srv->delta) {
        sh_server_destroy(srv);
        return NULL;
    }
    if (srv->cfg.has_lobby_caps) {
        sh_lobby_set_caps(srv->lobby, &srv->cfg.lobby_caps);
    }

    srv->epoll_fd = epoll_create1(EPOLL_CLOEXEC);
    srv->wakeup_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    srv->timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (srv->epoll_fd < 0 || srv->wakeup_fd < 0 || srv->timer_fd < 0) {
        sh_server_destroy(srv);
        return NULL;
    }

    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    its.it_interval.tv_sec = (time_t)(srv->cfg.heartbeat_tick_ms / 1000u);
    its.it_interval.tv_nsec = (long)((srv->cfg.heartbeat_tick_ms % 1000u) * 1000000u);
    its.it_value = its.it_interval;
    if (timerfd_settime(srv->timer_fd, 0, &its, NULL) != 0) {
        sh_server_destroy(srv);
        return NULL;
    }

    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN;
    ev.data.fd = srv->wakeup_fd;
    if (epoll_ctl(srv->epoll_fd, EPOLL_CTL_ADD, srv->wakeup_fd, &ev) != 0) {
        sh_server_destroy(srv);
        return NULL;
    }
    ev.data.fd = srv->timer_fd;
    if (epoll_ctl(srv->epoll_fd, EPOLL_CTL_ADD, srv->timer_fd, &ev) != 0) {
        sh_server_destroy(srv);
        return NULL;
    }

    return srv;
}

SH_API void sh_server_destroy(ShServer *srv) {
    if (!srv) return;
    if (srv->conns) {
        for (uint32_t i = 0; i < srv->max_conns; i++) {
            if (srv->conns[i].active) {
                conn_close(srv, (int32_t)i);
            }
        }
    }
    if (srv->listen_fd >= 0) close(srv->listen_fd);
    if (srv->timer_fd >= 0)  close(srv->timer_fd);
    if (srv->wakeup_fd >= 0) close(srv->wakeup_fd);
    if (srv->epoll_fd >= 0)  close(srv->epoll_fd);

    slab_destroy(&srv->rx_slab);
    slab_destroy(&srv->tx_slab);

    if (srv->delta) sh_delta_destroy(srv->delta);
    if (srv->mm)    sh_mm_destroy(srv->mm);
    if (srv->lobby) sh_lobby_destroy(srv->lobby);

    free(srv->conns);
    free(srv->conn_free);
    free(srv->fd_to_conn);
    free(srv->session_to_conn);
    free(srv->hb_heads);
    free(srv->bcast_buf);
    free(srv->json_tmp);
    free(srv);
}

SH_API int sh_server_listen(ShServer *srv) {
    if (!srv) return -1;
    if (srv->listen_fd >= 0) return 0;

    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;

    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef SO_REUSEPORT
    if (srv->cfg.reuse_port) {
        (void)setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
    }
#endif
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(srv->cfg.port);

    if (srv->cfg.bind_host && srv->cfg.bind_host[0] != '\0') {
        if (strcasecmp(srv->cfg.bind_host, "localhost") == 0) {
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        } else if (strcmp(srv->cfg.bind_host, "*") == 0 ||
                   strcasecmp(srv->cfg.bind_host, "any") == 0) {
            addr.sin_addr.s_addr = htonl(INADDR_ANY);
        } else if (inet_pton(AF_INET, srv->cfg.bind_host, &addr.sin_addr) != 1) {
            close(fd);
            return -1;
        }
    } else if (srv->cfg.bind_loopback) {
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    } else {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    }

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    if (listen(fd, 4096) != 0) {
        close(fd);
        return -1;
    }

    struct sockaddr_in actual;
    socklen_t alen = sizeof(actual);
    if (getsockname(fd, (struct sockaddr *)&actual, &alen) == 0) {
        srv->bound_port = ntohs(actual.sin_port);
    } else {
        srv->bound_port = srv->cfg.port;
    }

    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN;
    ev.data.fd = fd;
    if (epoll_ctl(srv->epoll_fd, EPOLL_CTL_ADD, fd, &ev) != 0) {
        close(fd);
        return -1;
    }

    srv->listen_fd = fd;
    return 0;
}

SH_API uint16_t sh_server_port(const ShServer *srv) {
    return srv ? srv->bound_port : 0u;
}

SH_API int sh_server_step(ShServer *srv, int timeout_ms) {
    if (!srv || srv->epoll_fd < 0) return -1;

    struct epoll_event events[SH_SRV_EPOLL_MAX_EVENTS];
    int n = epoll_wait(srv->epoll_fd, events, SH_SRV_EPOLL_MAX_EVENTS, timeout_ms);
    if (n < 0) {
        if (errno == EINTR) return 0;
        return -1;
    }

    for (int i = 0; i < n; i++) {
        int fd = events[i].data.fd;
        uint32_t ev = events[i].events;

        if (fd == srv->listen_fd) {
            srv_accept_all(srv);
            continue;
        }
        if (fd == srv->timer_fd) {
            srv_on_timer_tick(srv);
            continue;
        }
        if (fd == srv->wakeup_fd) {
            uint64_t v = 0;
            while (read(srv->wakeup_fd, &v, sizeof(v)) > 0) {}
            continue;
        }

        if (fd < 0 || fd >= srv->fd_map_cap) continue;
        int32_t idx = srv->fd_to_conn[fd];
        if (idx < 0 || !srv->conns[idx].active) continue;

        if (ev & (EPOLLERR | EPOLLHUP)) {
            conn_close(srv, idx);
            continue;
        }
        if (ev & EPOLLOUT) {
            if (!conn_flush_tx(srv, idx)) continue;
        }
        if (ev & (EPOLLIN | EPOLLRDHUP)) {
            conn_handle_read(srv, idx);
        }
    }
    return n;
}

SH_API int sh_server_run(ShServer *srv) {
    if (!srv) return -1;
    if (srv->listen_fd < 0 && sh_server_listen(srv) != 0) return -1;
    while (!atomic_load_explicit(&srv->stop_flag, memory_order_acquire)) {
        if (sh_server_step(srv, 250) < 0) return -1;
    }
    return 0;
}

SH_API void sh_server_stop(ShServer *srv) {
    if (!srv) return;
    atomic_store_explicit(&srv->stop_flag, true, memory_order_release);
    if (srv->wakeup_fd >= 0) {
        uint64_t one = 1u;
        ssize_t r = write(srv->wakeup_fd, &one, sizeof(one));
        (void)r;
    }
}

SH_API void sh_server_get_stats(const ShServer *srv, ShServerStats *out_stats) {
    if (!srv || !out_stats) return;
    *out_stats = srv->stats;
    out_stats->online = sh_lobby_online_count(srv->lobby);
    out_stats->rooms = sh_lobby_room_count(srv->lobby);
    out_stats->listed_rooms = sh_lobby_listed_count(srv->lobby);
    out_stats->queue_entries = sh_mm_entry_count(srv->mm);
    out_stats->rss_kb = srv_read_rss_kb();
    out_stats->uptime_ms = srv_mono_ms() - srv->started_mono_ms;
}

SH_API ShLobby *sh_server_lobby(ShServer *srv) {
    return srv ? srv->lobby : NULL;
}

SH_API ShMatchmaker *sh_server_matchmaker(ShServer *srv) {
    return srv ? srv->mm : NULL;
}

SH_API ShStateDelta *sh_server_state_delta(ShServer *srv) {
    return srv ? srv->delta : NULL;
}

SH_API bool sh_server_send_text(
    ShServer *srv, uint32_t conn_id, const char *utf8, size_t len, bool droppable_snap)
{
    if (!srv || conn_id == 0u || conn_id > srv->max_conns || (!utf8 && len > 0u)) return false;
    int32_t idx = (int32_t)(conn_id - 1u);
    return conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)utf8, len, droppable_snap);
}

SH_API uint32_t sh_server_broadcast_text(
    ShServer *srv, const uint32_t *conn_ids, uint32_t count,
    const char *utf8, size_t len, bool droppable_snap)
{
    if (!srv || !conn_ids || count == 0u || (!utf8 && len > 0u)) return 0u;

    size_t need = len + SH_WS_MAX_HEADER_LEN;
    if (need > srv->bcast_cap) {
        size_t ncap = srv->bcast_cap ? srv->bcast_cap : SH_SRV_BROADCAST_INIT_CAP;
        while (ncap < need) ncap *= 2u;
        uint8_t *nb = (uint8_t *)realloc(srv->bcast_buf, ncap);
        if (!nb) return 0u;
        srv->bcast_buf = nb;
        srv->bcast_cap = ncap;
    }

    /* Encode the RFC 6455 TEXT frame ONCE into shared scratch buffer */
    size_t frame_len = sh_ws_frame_encode(
        srv->bcast_buf, srv->bcast_cap, SH_WS_OP_TEXT, true, false,
        (const uint8_t *)utf8, len);
    if (frame_len == 0u) return 0u;

    uint32_t sent = 0u;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t cid = conn_ids[i];
        if (cid == 0u || cid > srv->max_conns) continue;
        int32_t idx = (int32_t)(cid - 1u);
        if (conn_send_preencoded_ws(srv, idx, srv->bcast_buf, frame_len, droppable_snap)) {
            sent++;
        }
    }
    return sent;
}

SH_API bool sh_server_close_conn(
    ShServer *srv, uint32_t conn_id, uint16_t ws_code, const char *reason)
{
    if (!srv || conn_id == 0u || conn_id > srv->max_conns) return false;
    int32_t idx = (int32_t)(conn_id - 1u);
    if (!srv->conns[idx].active) return false;
    if (ws_code >= 1000u) {
        conn_send_ws_close(srv, idx, ws_code, reason);
    }
    conn_close(srv, idx);
    return true;
}
