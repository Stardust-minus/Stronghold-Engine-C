#define _GNU_SOURCE

#include "stronghold/sh_server.h"
#include "stronghold/sh_deflate.h"
#include "stronghold/sh_live_match.h"
#include "stronghold/sh_match_rules.h"
#include "stronghold/sh_cluster.h"
#include "stronghold/sh_cluster_proxy.h"
#include "stronghold/sh_persist.h"

/* Isolate sh_data.h typedef/enum names that also exist in sh_match.h / sh_lobby.h / sh_content.h */
#define ShChessDef     ShDataChessDef
#define ShBondDef      ShDataBondDef
#define ShBbEntry      ShDataBbEntry
#define SH_DIFF_FUNNY  SH_DATA_DIFF_FUNNY
#define SH_DIFF_NORMAL SH_DATA_DIFF_NORMAL
#define SH_DIFF_HARD   SH_DATA_DIFF_HARD
#define SH_DIFF_ABYSS  SH_DATA_DIFF_ABYSS
#include "stronghold/sh_data.h"
#undef ShChessDef
#undef ShBondDef
#undef ShBbEntry
#undef SH_DIFF_FUNNY
#undef SH_DIFF_NORMAL
#undef SH_DIFF_HARD
#undef SH_DIFF_ABYSS

#include "stronghold/sh_kits_shared.h"
#include "stronghold/sh_versions.h"
#include "stronghold/sh_settings.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/resource.h>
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
#define SH_SRV_MAX_ROUND_WAVES    8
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

static inline int64_t srv_mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * INT64_C(1000000000) + (int64_t)ts.tv_nsec;
}

static inline int64_t srv_cpu_us(void) {
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) != 0) return 0;
    return (int64_t)ru.ru_utime.tv_sec * INT64_C(1000000) + (int64_t)ru.ru_utime.tv_usec +
           (int64_t)ru.ru_stime.tv_sec * INT64_C(1000000) + (int64_t)ru.ru_stime.tv_usec;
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
    SH_CONN_FREE       = 0,
    SH_CONN_HTTP       = 1,
    SH_CONN_WS         = 2,
    SH_CONN_CLUSTER    = 3,
    SH_CONN_COORD_LINK = 4,
    SH_CONN_GAME_LINK  = 5
} ShConnState;

typedef struct ShConn {
    int             fd;
    uint32_t        conn_id;       /* 1-based slot id */
    uint8_t         state;         /* ShConnState */
    bool            active;
    bool            alive;
    bool            is_virtual;    /* Coordinator virtual client routed via SH_CONN_CLUSTER */
    bool            ws_is_client;  /* Ingress outbound client-side WS (mask outgoing, accept unmasked incoming) */
    bool            epoll_out_armed;
    bool            close_after_tx;
    bool            corked;
    bool            use_lanes;
    bool            rx_heap;
    bool            tx_heap;
    bool            frag_active;
    bool            frag_compressed;
    bool            deflate_enabled;
    uint8_t         deflate_srv_wb;

    /* Cluster link / game-node relay linkage */
    int32_t         link_parent_idx; /* Virtual conn -> ingress link idx; GAME_LINK -> browser client idx */
    uint32_t        link_remote_id;  /* Ingress conn_id for virtual conn */
    int32_t         game_conn_idx;   /* Ingress browser client -> bound SH_CONN_GAME_LINK idx (-1 if lobby) */
    char            remote_ip[64];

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
    double          rl_gen_tokens;
    double          rl_heavy_tokens;
    int64_t         rl_gen_last_ms;
    int64_t         rl_heavy_last_ms;
    uint32_t        rl_drops;
    int64_t         rl_drop_win_ms;
    ShLaneBundle    lanes;
    char            subprotocol[SH_SERVER_SUBPROTO_MAX];

    /* Cluster game / HTTP body / signed identity state */
    bool            is_cluster_game;
    bool            has_identity;
    bool            identity_fresh;
    size_t          http_max_rx;
    char            identity_sub[23];
    char            identity_tok[SH_IDENTITY_MAX_LEN + 1u];
    int64_t         last_netq_ms;
} ShConn;

typedef struct ShNetQGroup {
    char     isp[24];
    char     device[16];
    uint8_t  lanes;
    uint32_t seconds;
    uint32_t reports;
} ShNetQGroup;

typedef struct ShVersionBundle {
    bool                 loaded;
    const ShDataStore   *ds;
    const char          *data_dir;
    ShGameData          *gd;
    ShMatchRulesCatalog *rules_catalog;
    ShMatchCatalog       catalog;
    ShSharedItemPool     init_item_pool;
    bool                 has_item_pool;
    int32_t              chess_def_ids[SH_MAX_CHESS_DEFS];
    bool                 has_chess_def_ids;
    const char          *item_id_ptrs[SH_MAX_ITEM_DEFS];
    const char          *bond_id_ptrs[SH_MATCH_MAX_BONDS];
    const char          *band_id_ptrs[SH_DATA_MAX_BANDS];
    int32_t              active_stage_idxs[SH_DATA_MAX_STAGES];
    int32_t              active_stage_count;
    const ShGrid        *default_grid;
    ShWaveTemplate      *round_waves[SH_SRV_MAX_ROUND_WAVES];
    int32_t              round_wave_count;
    ShWaveTemplate      *boss_wave;
    bool                 has_diy_bring;
    int64_t              info_check_ms;
    int64_t              band_draft_ms;
    int64_t              custom_check_ms;
    int64_t              sp_draft_ms;
    char                 season[32];
} ShVersionBundle;

typedef struct ShRoomMatch {
    ShLiveMatch    *lm;
    int32_t         seat_sessions[SH_MAX_PLAYER_CAPACITY];
    int32_t         seat_count;
    int32_t         room_idx;
    bool            prepared;
    bool            cluster_bound;
    bool            receipt_emitted;
    ShTicketClaims  ticket_claims;
    ShTicketClaims  seat_ticket_claims[SH_MAX_PLAYER_CAPACITY];
    bool            seat_ticket_valid[SH_MAX_PLAYER_CAPACITY];
    ShTicketClaims  spec_ticket_claims;
    bool            spec_ticket_valid;
    int32_t         spec_watch_sessions[SH_LOBBY_SPECTATORS_CAP];
    int32_t         spec_watch_seats[SH_LOBBY_SPECTATORS_CAP];
    bool            remote_match;
    int32_t         remote_node_idx;
    uint32_t        remote_match_id;
    char            remote_room_code[8];
    char            remote_tickets[SH_MAX_PLAYER_CAPACITY][SH_TICKET_MAX_BYTES + 1u];
    ShMatchPhase    last_cp_phase;
    int32_t         last_cp_round;
} ShRoomMatch;

#define SH_SRV_PERF_SAMPLE_MS     10000
#define SH_SRV_PERF_FIRST_MS       1000
#define SH_SRV_PERF_MAX_SAMPLES     512u
#define SH_SRV_TELEMETRY_PUSH_MS   5000
#define SH_SRV_TELEMETRY_STALE_MS 30000

typedef struct ShServerPerf {
    bool     ready;
    int64_t  window_start_mono_ms;
    int64_t  sampled_at_ms;
    int64_t  prev_cpu_us;
    int64_t  active_ns;
    double   tick_lat_ms[SH_SRV_PERF_MAX_SAMPLES];
    uint32_t tick_lat_cnt;
    uint32_t tick_lat_cursor;
    int32_t  window_ms;
    double   cpu_percent;
    double   rss_mib;
    double   heap_mib;
    double   elu_percent;
    double   p95_ms;
    double   p99_ms;
    char     load_state[16];
    int64_t  last_telemetry_push_ms;
} ShServerPerf;

struct ShServer {
    ShServerConfig  cfg;
    int             listen_fd;
    int             epoll_fd;
    int             timer_fd;
    int             match_timer_fd;
    int             wakeup_fd;
    uint16_t        bound_port;
    atomic_bool     stop_flag;
    int64_t         started_mono_ms;

    /* Static & repo asset roots */
    bool            has_repo_root;
    char            repo_root[PATH_MAX];
    size_t          repo_root_len;
    bool            has_public_root;
    char            public_root[PATH_MAX];
    size_t          public_root_len;
    bool            has_data_root;
    char            data_root[PATH_MAX];
    size_t          data_root_len;
    bool            has_shared_root;
    char            shared_root[PATH_MAX];
    size_t          shared_root_len;
    bool            has_sim_root;
    char            sim_root[PATH_MAX];
    size_t          sim_root_len;
    bool            has_packs_root;
    char            packs_root[PATH_MAX];
    size_t          packs_root_len;
    bool            data_dir_explicit;
    ShVersionSets  *versions;
    ShSettingsCatalog *settings_cats[SH_OFFICIAL_VERSION_COUNT];
    ShVersionBundle   *ver_bundles[SH_OFFICIAL_VERSION_COUNT];

    /* Slab-allocated connection pool + O(1) maps */
    ShConn         *conns;
    uint32_t        max_conns;
    int32_t        *conn_free;
    uint32_t        conn_free_top;
    int32_t        *fd_to_conn;
    int             fd_map_cap;
    int32_t        *session_to_conn;
    char          (*session_tokens)[36];
    uint8_t        *session_kicked;
    uint32_t        session_map_cap;

    /* Zero-malloc-per-packet buffer slabs */
    ShBufSlab       rx_slab;
    ShBufSlab       tx_slab;

    /* 30-slice heartbeat wheel */
    int32_t        *hb_heads;
    uint32_t        hb_slices;
    uint32_t        hb_cursor;

    /* Shared scratch buffers (single-buffer broadcast, deflate & JSON encoding) */
    uint8_t        *bcast_buf;
    size_t          bcast_cap;
    uint8_t        *bcast_comp_buf;
    size_t          bcast_comp_cap;
    uint8_t        *deflate_buf;
    size_t          deflate_cap;
    uint8_t        *inflate_buf;
    size_t          inflate_cap;
    ShWsDeflateCtx *deflate_ctxs[16]; /* stateless shared contexts indexed by server window bits 9..15 */
    char           *json_tmp;
    size_t          json_tmp_cap;

    /* Subsystems */
    ShLobby        *lobby;
    ShMatchmaker   *mm;
    ShStateDelta   *delta;
    uint32_t        presence_cursor;
    uint64_t        auto_pid_seq;

    /* Shared immutable GameData, rules catalog, 277-kit registry, battle pool & live matches */
    ShDataStore         *ds;
    ShGameData          *gd;
    ShMatchRulesCatalog *rules_catalog;
    ShOpKitRegistry     *opkit_registry;
    char                *diy_kitted_json;
    size_t               diy_kitted_len;
    ShMatchCatalog       catalog;
    ShSharedItemPool init_item_pool;
    bool             has_item_pool;
    int32_t          chess_def_ids[SH_MAX_CHESS_DEFS];
    bool             has_chess_def_ids;
    ShGrid          *owned_default_grid;
    const ShGrid    *default_grid;
    int32_t          active_stage_idxs[SH_DATA_MAX_STAGES];
    int32_t          active_stage_count;
    ShWaveTemplate  *round_waves[SH_SRV_MAX_ROUND_WAVES];
    int32_t          round_wave_count;
    ShWaveTemplate  *boss_wave;
    ShBattlePool    *battle_pool;

    ShRoomMatch     *room_matches;
    uint32_t         room_match_cap;
    uint32_t         active_matches;
    uint32_t         next_match_id;

    /* Real string ID tables for ShLiveMatchConfig (owned by ds lifetime) */
    const char      *item_id_ptrs[SH_MAX_ITEM_DEFS];
    const char      *bond_id_ptrs[SH_MATCH_MAX_BONDS];
    const char      *band_id_ptrs[SH_DATA_MAX_BANDS];

    /* Production cluster auth, keyrings, OnlineLimit & persistence */
    char                  node_id[SH_TICKET_MAX_STR + 1];
    bool                  has_cluster_auth;
    uint8_t               cluster_key[SH_SHA256_BLOCK_SIZE];
    size_t                cluster_key_len;
    ShTicketAuthority     ticket_auth;
    ShRpcAuth             rpc_auth;
    ShLinkAuth            link_auth;
    ShLinkAuth            coord_link_auth; /* Ingress -> coordinator link auth (scope = "coordinator") */
    ShRpcAuth             coord_rpc_auth;  /* Game-node -> coordinator RPC auth (scope = "coordinator") */
    ShClusterNode         game_nodes[SH_CPROXY_MAX_NODES];
    uint32_t              game_node_count;
    uint32_t              game_node_rr;
    char                  coord_host[SH_CPROXY_HOST_MAX];
    uint16_t              coord_port;
    int32_t               coord_link_idx;
    int64_t               last_coord_retry_ms;
    int64_t               last_coord_ping_ms;
    uint32_t              remote_matches;
    ShKeyring             id_ring;
    ShKeyring             rc_ring;
    bool                  id_keys_from_file;
    bool                  rc_keys_from_file;
    uint32_t              id_issued_cnt;
    uint32_t              rc_issued_cnt;
    bool                  has_online_limit;
    ShOnlineLimit         online_limit;
    bool                  last_maintenance;
    uint64_t              maint_presence_seq;
    atomic_bool           force_limit_poll;
    atomic_uint_least64_t limit_poll_gen;
    uint64_t              prepared_matches;

    /* Owner mark file (SP_OWNER_FILE) */
    bool                  has_owner_file;
    char                  owner_key_sha256[65];
    char                  owner_reserved[32][64];
    uint32_t              owner_reserved_count;

    /* Reconnect & net.q telemetry for /healthz */
    uint32_t              hello_resumed;
    uint32_t              hello_fresh;
    uint32_t              hello_unknown_token;
    uint32_t              hello_in_use;
    uint32_t              dep_afk_online;
    uint32_t              dep_afk_offline;
    uint32_t              dep_kicked;
    uint32_t              dep_expired;
    ShNetQGroup           netq_groups[64];
    uint32_t              netq_group_count;
    uint32_t              netq_reports;

    ShPersister          *persister;
    uint8_t              *cp_buf;
    size_t                cp_cap;

    /* Telemetry counters & process load metrics */
    ShServerPerf    perf;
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
    char (*ntok)[36] = (char (*)[36])realloc(srv->session_tokens, (size_t)ncap * sizeof(*ntok));
    if (!ntok) {
        srv->session_to_conn = nmap;
        return false;
    }
    uint8_t *nkick = (uint8_t *)realloc(srv->session_kicked, (size_t)ncap * sizeof(uint8_t));
    if (!nkick) {
        srv->session_to_conn = nmap;
        srv->session_tokens = ntok;
        return false;
    }
    for (uint32_t i = srv->session_map_cap; i < ncap; i++) {
        nmap[i] = -1;
        ntok[i][0] = '\0';
        nkick[i] = 0u;
    }
    srv->session_to_conn = nmap;
    srv->session_tokens = ntok;
    srv->session_kicked = nkick;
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
static void conn_process_ws(ShServer *srv, int32_t idx);
static void srv_ingress_ensure_coord_link(ShServer *srv, int64_t now_ms);
static void srv_coord_send_bind_to_conn(
    ShServer *srv, int32_t cidx, const ShClusterNode *gn,
    uint32_t match_id, int32_t seat, const char *ticket);
static void srv_coord_reissue_and_send_bind(
    ShServer *srv, int32_t cidx, const ShRoomMatch *rm,
    int32_t seat, int32_t sidx, int64_t now_ms);
static void srv_coord_send_spectator_bind(
    ShServer *srv, int32_t cidx, const ShRoomMatch *rm, int64_t now_ms);
static void srv_coord_send_unbind_to_conn(ShServer *srv, int32_t cidx, uint32_t match_id);
static void srv_gamenode_notify_ended(ShServer *srv, const char *room_code, uint32_t match_id);
static void srv_gamenode_notify_kicked(ShServer *srv, const char *room_code, uint32_t match_id, const char *player_id);
static bool srv_coord_dispatch_remote_match(
    ShServer *srv, int32_t room_idx, const ShRoom *r,
    const int32_t *seat_sessions, int32_t num_players,
    uint32_t match_id, int64_t now_ms);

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

static bool srv_ensure_u8_buf(uint8_t **buf, size_t *cap, size_t need) {
    if (*cap >= need && *buf != NULL) return true;
    size_t ncap = *cap ? *cap : 4096u;
    while (ncap < need) {
        if (ncap > (SIZE_MAX / 2u)) return false;
        ncap *= 2u;
    }
    uint8_t *nb = (uint8_t *)realloc(*buf, ncap);
    if (!nb) return false;
    *buf = nb;
    *cap = ncap;
    return true;
}

static ShWsDeflateCtx *srv_get_deflate_ctx(ShServer *srv, uint8_t wb) {
    if (wb < SH_DEFLATE_MIN_WINDOW_BITS || wb > SH_DEFLATE_MAX_WINDOW_BITS) {
        wb = SH_DEFLATE_MAX_WINDOW_BITS;
    }
    if (!srv->deflate_ctxs[wb]) {
        ShWsDeflateOffer off;
        memset(&off, 0, sizeof(off));
        off.server_no_context_takeover = true;
        off.client_no_context_takeover = true;
        off.server_max_window_bits = wb;
        off.client_max_window_bits = SH_DEFLATE_MAX_WINDOW_BITS;
        srv->deflate_ctxs[wb] = sh_ws_deflate_create(&off);
    }
    return srv->deflate_ctxs[wb];
}

static bool conn_is_ws_like(uint8_t st) {
    return st == SH_CONN_WS || st == SH_CONN_CLUSTER ||
           st == SH_CONN_COORD_LINK || st == SH_CONN_GAME_LINK;
}

static bool conn_send_ws_frame_ex(
    ShServer *srv, int32_t idx, uint8_t opcode, bool rsv1,
    const uint8_t *payload, size_t payload_len, bool droppable_snap)
{
    if (idx < 0 || (uint32_t)idx >= srv->max_conns) return false;
    ShConn *c = &srv->conns[idx];
    if (!c->active || !conn_is_ws_like(c->state)) return false;

    /* Coordinator virtual client: wrap TEXT payload in SH_LINK_OP_DATA over parent ingress link */
    if (c->is_virtual) {
        if (opcode != SH_WS_OP_TEXT || c->link_parent_idx < 0) return false;
        size_t need = payload_len + 32u;
        uint8_t stack_buf[4096];
        uint8_t *buf = stack_buf;
        if (need > sizeof(stack_buf)) {
            buf = (uint8_t *)malloc(need);
            if (!buf) return false;
        }
        size_t elen = sh_link_encode_data(buf, need, c->link_remote_id, payload, payload_len);
        bool ok = false;
        if (elen > 0u) {
            ok = conn_send_ws_frame_ex(srv, c->link_parent_idx, SH_WS_OP_BIN, false, buf, elen, droppable_snap);
        }
        if (buf != stack_buf) free(buf);
        return ok;
    }

    if (droppable_snap && (c->tx_len + payload_len + 14u > srv->cfg.snap_drop_bytes)) {
        srv->stats.dropped_snaps++;
        return false;
    }
    if (c->tx_len + payload_len + 14u > srv->cfg.hard_buffer_bytes) {
        srv->stats.backpressure_closes++;
        conn_close(srv, idx);
        return false;
    }

    /* Outbound client-side WS (ingress -> coordinator / game-node): RFC 6455 requires masking */
    if (c->ws_is_client) {
        uint8_t hdr[14];
        size_t hlen = sh_ws_encode_header(hdr, opcode, true, rsv1, (uint64_t)payload_len);
        hdr[1] |= 0x80u; /* MASK bit */
        uint8_t mkey[4] = { 0x5Au, 0xA5u, 0x3Cu, 0xC3u };
        uint32_t r = (uint32_t)(srv->stats.tx_frames + (uint64_t)idx * 2654435761u + 1u);
        mkey[0] ^= (uint8_t)(r & 0xFFu);
        mkey[1] ^= (uint8_t)((r >> 8) & 0xFFu);
        mkey[2] ^= (uint8_t)((r >> 16) & 0xFFu);
        mkey[3] ^= (uint8_t)((r >> 24) & 0xFFu);
        memcpy(hdr + hlen, mkey, 4u);
        hlen += 4u;

        uint8_t stack_m[4096];
        uint8_t *mbuf = stack_m;
        if (payload_len > sizeof(stack_m)) {
            mbuf = (uint8_t *)malloc(payload_len);
            if (!mbuf) return false;
        }
        uint32_t mkey_u32 = ((uint32_t)mkey[0] << 24) | ((uint32_t)mkey[1] << 16) |
                            ((uint32_t)mkey[2] << 8)  | (uint32_t)mkey[3];
        if (payload_len > 0u) {
            memcpy(mbuf, payload, payload_len);
            sh_ws_mask_inplace(mbuf, payload_len, mkey_u32);
        }
        bool ok = true;
        if (!conn_send_raw(srv, idx, hdr, hlen) ||
            (payload_len > 0u && !conn_send_raw(srv, idx, mbuf, payload_len))) {
            ok = false;
        } else {
            srv->stats.tx_frames++;
        }
        if (mbuf != stack_m) free(mbuf);
        return ok;
    }

    uint8_t hdr[10];
    size_t hlen = sh_ws_encode_header(hdr, opcode, true, rsv1, (uint64_t)payload_len);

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

static bool conn_send_ws_frame(
    ShServer *srv, int32_t idx, uint8_t opcode, const uint8_t *payload, size_t payload_len,
    bool droppable_snap)
{
    return conn_send_ws_frame_ex(srv, idx, opcode, false, payload, payload_len, droppable_snap);
}

static void conn_send_ws_close(ShServer *srv, int32_t idx, uint16_t code, const char *reason) {
    if (idx < 0 || (uint32_t)idx >= srv->max_conns) return;
    ShConn *c = &srv->conns[idx];
    if (!c->active || !conn_is_ws_like(c->state)) return;
    if (c->is_virtual) {
        if (c->link_parent_idx >= 0) {
            uint8_t cbuf[256];
            size_t rlen = reason ? strlen(reason) : 0u;
            if (rlen > 123u) rlen = 123u;
            size_t elen = sh_link_encode_close(
                cbuf, sizeof(cbuf), c->link_remote_id, code,
                (const uint8_t *)(reason ? reason : ""), rlen);
            if (elen > 0u) {
                (void)conn_send_ws_frame(srv, c->link_parent_idx, SH_WS_OP_BIN, cbuf, elen, false);
            }
        }
        return;
    }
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
    bool was_virtual = c->is_virtual;
    int32_t prev_parent = c->link_parent_idx;
    uint32_t prev_remote_id = c->link_remote_id;
    int32_t prev_game_conn = c->game_conn_idx;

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
    c->frag_compressed = false;
    c->deflate_enabled = false;
    c->deflate_srv_wb = SH_DEFLATE_MAX_WINDOW_BITS;

    c->state = SH_CONN_FREE;
    c->session_idx = -1;
    c->session_id = 0u;
    c->is_virtual = false;
    c->ws_is_client = false;
    c->link_parent_idx = -1;
    c->link_remote_id = 0u;
    c->game_conn_idx = -1;
    c->remote_ip[0] = '\0';
    c->epoll_out_armed = false;
    c->close_after_tx = false;
    c->corked = false;
    c->is_cluster_game = false;
    c->has_identity = false;
    c->http_max_rx = 0u;
    c->identity_sub[0] = '\0';

    if (srv->stats.active_conns > 0u) srv->stats.active_conns--;
    if (prev_state == SH_CONN_WS && srv->stats.ws_conns > 0u) srv->stats.ws_conns--;
    if (prev_state == SH_CONN_CLUSTER && srv->stats.cluster_conns > 0u) srv->stats.cluster_conns--;
    if (prev_state == SH_CONN_COORD_LINK && srv->coord_link_idx == idx) {
        srv->coord_link_idx = -1;
    }

    srv->conn_free[srv->conn_free_top++] = idx;

    /* Cluster link teardown cascades */
    if (prev_state == SH_CONN_CLUSTER) {
        /* Ingress link dropped on coordinator: close all virtual clients owned by this link */
        for (uint32_t vi = 0u; vi < srv->max_conns; vi++) {
            if (srv->conns[vi].active && srv->conns[vi].is_virtual &&
                srv->conns[vi].link_parent_idx == idx) {
                srv->conns[vi].link_parent_idx = -1;
                conn_close(srv, (int32_t)vi);
            }
        }
    } else if (prev_state == SH_CONN_COORD_LINK) {
        /* Coordinator link dropped on ingress: close all proxied browser clients so they reconnect cleanly */
        for (uint32_t ci = 0u; ci < srv->max_conns; ci++) {
            if (srv->conns[ci].active && srv->conns[ci].state == SH_CONN_WS) {
                conn_send_ws_close(srv, (int32_t)ci, 1013u, "coordinator link lost");
                conn_close(srv, (int32_t)ci);
            }
        }
    } else if (prev_state == SH_CONN_GAME_LINK) {
        if (prev_parent >= 0 && (uint32_t)prev_parent < srv->max_conns &&
            srv->conns[prev_parent].active && srv->conns[prev_parent].game_conn_idx == idx) {
            srv->conns[prev_parent].game_conn_idx = -1;
        }
    } else if (prev_state == SH_CONN_WS) {
        if (was_virtual && prev_parent >= 0) {
            uint8_t cbuf[64];
            size_t elen = sh_link_encode_close(cbuf, sizeof(cbuf), prev_remote_id, 1000u, (const uint8_t *)"", 0u);
            if (elen > 0u) {
                (void)conn_send_ws_frame(srv, prev_parent, SH_WS_OP_BIN, cbuf, elen, false);
            }
        }
        if (srv->cfg.role == SH_ROLE_INGRESS) {
            if (srv->coord_link_idx >= 0) {
                uint8_t cbuf[64];
                size_t elen = sh_link_encode_close(cbuf, sizeof(cbuf), cid, 1000u, (const uint8_t *)"", 0u);
                if (elen > 0u) {
                    (void)conn_send_ws_frame(srv, srv->coord_link_idx, SH_WS_OP_BIN, cbuf, elen, false);
                }
            }
            if (prev_game_conn >= 0 && (uint32_t)prev_game_conn < srv->max_conns &&
                srv->conns[prev_game_conn].active) {
                srv->conns[prev_game_conn].link_parent_idx = -1;
                conn_close(srv, prev_game_conn);
            }
        }
    }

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
            bool gn_spec = (srv->cfg.role == SH_ROLE_GAME_NODE && s->is_spectator);
            if (gn_spec) {
                bool rdisp = false;
                if (ridx >= 0) (void)sh_lobby_leave_room(srv->lobby, sidx, now_ms, &rdisp);
                sh_lobby_unregister_session(srv->lobby, sidx, now_ms);
            } else if (ridx >= 0) {
                if ((uint32_t)ridx < srv->room_match_cap && srv->room_matches[ridx].lm) {
                    ShRoomMatch *rm = &srv->room_matches[ridx];
                    for (int32_t ms = 0; ms < rm->seat_count; ms++) {
                        if (rm->seat_sessions[ms] == sidx) {
                            sh_live_match_unbind_socket(rm->lm, ms);
                            sh_live_match_set_connected(rm->lm, ms, false, true, now_ms);
                            break;
                        }
                    }
                }
                (void)sh_lobby_set_connected(srv->lobby, sidx, false, now_ms);
                broadcast_room_state(srv, ridx, now_ms);
            } else {
                (void)sh_lobby_set_connected(srv->lobby, sidx, false, now_ms);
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

static bool js_get_f64(const uint8_t *obj, size_t len, const char *key, double *out) {
    const uint8_t *v = NULL;
    size_t vl = 0u;
    if (!js_find_field(obj, len, key, &v, &vl)) return false;
    if (vl == 0u || vl > 32u) return false;
    char tmp[40];
    memcpy(tmp, v, vl);
    tmp[vl] = '\0';
    errno = 0;
    char *end = NULL;
    double d = strtod(tmp, &end);
    if (errno != 0 || end != tmp + vl || !isfinite(d)) return false;
    *out = d;
    return true;
}

static int cmp_double_asc(const void *a, const void *b) {
    double da = *(const double *)a;
    double db = *(const double *)b;
    return (da < db) ? -1 : (da > db ? 1 : 0);
}

static double perf_round1(double v) {
    if (!isfinite(v) || v < 0.0) return 0.0;
    return floor(v * 10.0 + 0.5) / 10.0;
}

static const char *srv_perf_classify_load(double elu_pct, double p95_ms) {
    if (p95_ms >= 100.0 || (elu_pct >= 95.0 && p95_ms >= 50.0)) return "overloaded";
    if (elu_pct >= 85.0 || p95_ms >= 40.0) return "busy";
    return "normal";
}

static bool srv_is_valid_load_state(const char *s) {
    return s && (strcmp(s, "normal") == 0 ||
                 strcmp(s, "busy") == 0 ||
                 strcmp(s, "overloaded") == 0 ||
                 strcmp(s, "unknown") == 0);
}

static void srv_perf_record_step(ShServer *srv, int64_t busy_ns) {
    if (!srv || busy_ns < 0) return;
    ShServerPerf *p = &srv->perf;
    p->active_ns += busy_ns;
    double ms = (double)busy_ns / 1000000.0;
    p->tick_lat_ms[p->tick_lat_cursor % SH_SRV_PERF_MAX_SAMPLES] = ms;
    p->tick_lat_cursor++;
    if (p->tick_lat_cnt < SH_SRV_PERF_MAX_SAMPLES) p->tick_lat_cnt++;
}

static void srv_perf_sample(ShServer *srv, int64_t now_ms, bool force) {
    if (!srv) return;
    ShServerPerf *p = &srv->perf;
    int64_t mono_now = srv_mono_ms();
    int64_t elapsed_ms = mono_now - p->window_start_mono_ms;
    if (elapsed_ms < 0) elapsed_ms = 0;

    if (!force) {
        int64_t need_ms = (!p->ready || p->window_ms < SH_SRV_PERF_FIRST_MS)
                              ? SH_SRV_PERF_FIRST_MS
                              : SH_SRV_PERF_SAMPLE_MS;
        if (elapsed_ms < need_ms) return;
    }

    int32_t win_ms = (elapsed_ms < 1) ? 1 : (elapsed_ms > 300000 ? 300000 : (int32_t)elapsed_ms);
    int64_t cpu_us = srv_cpu_us();
    int64_t dcpu = (cpu_us >= p->prev_cpu_us) ? (cpu_us - p->prev_cpu_us) : 0;
    double cpu_pct = ((double)dcpu / ((double)win_ms * 1000.0)) * 100.0;
    if (!isfinite(cpu_pct) || cpu_pct < 0.0) cpu_pct = 0.0;
    if (cpu_pct > 100000.0) cpu_pct = 100000.0;

    double rss_mib = (double)srv_read_rss_kb() / 1024.0;
    if (!isfinite(rss_mib) || rss_mib < 0.0) rss_mib = 0.0;
    double heap_mib = rss_mib;

    double elu_pct = ((double)p->active_ns / ((double)win_ms * 1000000.0)) * 100.0;
    if (!isfinite(elu_pct) || elu_pct < 0.0) elu_pct = 0.0;
    if (elu_pct > 100.0) elu_pct = 100.0;

    double p95_ms = 0.0, p99_ms = 0.0;
    if (p->tick_lat_cnt > 0u) {
        double sorted[SH_SRV_PERF_MAX_SAMPLES];
        uint32_t cnt = p->tick_lat_cnt;
        if (cnt > SH_SRV_PERF_MAX_SAMPLES) cnt = SH_SRV_PERF_MAX_SAMPLES;
        memcpy(sorted, p->tick_lat_ms, (size_t)cnt * sizeof(double));
        qsort(sorted, (size_t)cnt, sizeof(double), cmp_double_asc);
        uint32_t i95 = (uint32_t)ceil((double)cnt * 0.95);
        if (i95 > 0u) i95--;
        if (i95 >= cnt) i95 = cnt - 1u;
        uint32_t i99 = (uint32_t)ceil((double)cnt * 0.99);
        if (i99 > 0u) i99--;
        if (i99 >= cnt) i99 = cnt - 1u;
        p95_ms = sorted[i95];
        p99_ms = sorted[i99];
    }

    p->window_ms = win_ms;
    p->cpu_percent = perf_round1(cpu_pct);
    p->rss_mib = perf_round1(rss_mib);
    p->heap_mib = perf_round1(heap_mib);
    p->elu_percent = perf_round1(elu_pct);
    p->p95_ms = perf_round1(p95_ms);
    p->p99_ms = perf_round1(p99_ms);
    snprintf(p->load_state, sizeof(p->load_state), "%s",
             srv_perf_classify_load(p->elu_percent, p->p95_ms));

    p->window_start_mono_ms = mono_now;
    p->sampled_at_ms = now_ms;
    p->prev_cpu_us = cpu_us;
    p->active_ns = 0;
    p->tick_lat_cnt = 0u;
    p->tick_lat_cursor = 0u;
    p->ready = true;
}

static void srv_format_public_game_label(const char *node_id, uint32_t fallback_slot, char out[24]) {
    uint32_t slot = 0u;
    if (node_id && node_id[0]) {
        /* Exact match "game-NN" or trailing digits in node_id (e.g. "game-01", "gn-2") */
        const char *p = node_id;
        size_t len = strlen(p);
        size_t dstart = len;
        while (dstart > 0u && isdigit((unsigned char)p[dstart - 1u])) dstart--;
        if (dstart < len) {
            unsigned long v = strtoul(p + dstart, NULL, 10);
            if (v >= 1ul && v <= 256ul) slot = (uint32_t)v;
        }
    }
    if (slot == 0u || slot > 256u) {
        slot = (fallback_slot >= 1u && fallback_slot <= 256u) ? fallback_slot : 1u;
    }
    snprintf(out, 24u, "game-%02u", slot);
}

static int srv_format_load_details_json(
    int32_t window_ms, int32_t age_ms,
    double cpu_pct, double rss_mib, double heap_mib,
    double elu_pct, double p95_ms, double p99_ms,
    char *buf, size_t cap)
{
    if (window_ms < 1) window_ms = 1;
    if (window_ms > 300000) window_ms = 300000;
    if (age_ms < 0) age_ms = 0;
    if (age_ms > SH_SRV_TELEMETRY_STALE_MS) age_ms = SH_SRV_TELEMETRY_STALE_MS;
    return snprintf(
        buf, cap,
        "{\"windowMs\":%d,\"ageMs\":%d,\"cpuPercent\":%.1f,"
        "\"rssMiB\":%.1f,\"heapMiB\":%.1f,\"eluPercent\":%.1f,"
        "\"p95Ms\":%.1f,\"p99Ms\":%.1f}",
        window_ms, age_ms,
        perf_round1(cpu_pct), perf_round1(rss_mib), perf_round1(heap_mib),
        perf_round1(elu_pct), perf_round1(p95_ms), perf_round1(p99_ms));
}

static int srv_format_cluster_load_json(ShServer *srv, int64_t now_ms, char *buf, size_t cap) {
    if (!srv || !buf || cap < 64u) return 0;

    if (srv->cfg.role == SH_ROLE_COORDINATOR && srv->game_node_count > 0u) {
        size_t pos = 0u;
        int n = snprintf(buf, cap, "{\"scope\":\"cluster\",\"nodes\":[");
        if (n <= 0 || (size_t)n >= cap) return 0;
        pos = (size_t)n;

        for (uint32_t gi = 0u; gi < srv->game_node_count; gi++) {
            const ShClusterNode *gn = &srv->game_nodes[gi];
            char label[24];
            srv_format_public_game_label(gn->node_id, gi + 1u, label);

            int64_t age = gn->has_telemetry
                              ? ((int64_t)gn->sample_age_ms + (now_ms - gn->telemetry_at_ms))
                              : -1;
            if (age < 0 && gn->has_telemetry) age = 0;
            bool fresh = gn->has_telemetry && age >= 0 && age <= SH_SRV_TELEMETRY_STALE_MS;
            const char *status = !gn->healthy ? "unavailable" : (fresh ? "ready" : "unknown");
            const char *lstate = (fresh && gn->healthy && srv_is_valid_load_state(gn->load_state))
                                     ? gn->load_state
                                     : "unknown";
            char details[256];
            if (fresh && gn->healthy) {
                (void)srv_format_load_details_json(
                    gn->window_ms, (int32_t)age,
                    gn->cpu_percent, gn->rss_mib, gn->heap_mib,
                    gn->elu_percent, gn->p95_ms, gn->p99_ms,
                    details, sizeof(details));
            } else {
                snprintf(details, sizeof(details), "null");
            }
            n = snprintf(buf + pos, cap - pos,
                         "%s{\"label\":\"%s\",\"status\":\"%s\",\"loadState\":\"%s\",\"loadDetails\":%s}",
                         gi ? "," : "", label, status, lstate, details);
            if (n <= 0 || pos + (size_t)n >= cap) return 0;
            pos += (size_t)n;
        }
        n = snprintf(buf + pos, cap - pos, "]}");
        if (n <= 0 || pos + (size_t)n >= cap) return 0;
        pos += (size_t)n;
        return (int)pos;
    }

    if (srv->cfg.role == SH_ROLE_GAME_NODE) {
        if (!srv->perf.ready) srv_perf_sample(srv, now_ms, true);
        char label[24];
        srv_format_public_game_label(srv->node_id, 1u, label);
        int64_t age = now_ms - srv->perf.sampled_at_ms;
        if (age < 0) age = 0;
        if (age > SH_SRV_TELEMETRY_STALE_MS) age = SH_SRV_TELEMETRY_STALE_MS;
        char details[256];
        (void)srv_format_load_details_json(
            srv->perf.window_ms, (int32_t)age,
            srv->perf.cpu_percent, srv->perf.rss_mib, srv->perf.heap_mib,
            srv->perf.elu_percent, srv->perf.p95_ms, srv->perf.p99_ms,
            details, sizeof(details));
        const char *lstate = srv_is_valid_load_state(srv->perf.load_state) ? srv->perf.load_state : "normal";
        int n = snprintf(buf, cap,
                         "{\"scope\":\"game\",\"nodes\":[{\"label\":\"%s\",\"status\":\"ready\","
                         "\"loadState\":\"%s\",\"loadDetails\":%s}]}",
                         label, lstate, details);
        return (n > 0 && (size_t)n < cap) ? n : 0;
    }

    return 0;
}

static void srv_gamenode_push_telemetry(ShServer *srv, int64_t now_ms) {
    if (!srv || srv->cfg.role != SH_ROLE_GAME_NODE) return;
    if (!srv->coord_host[0] || !srv->has_cluster_auth) return;
    if (!srv->perf.ready) return;
    if (srv->perf.last_telemetry_push_ms > 0 &&
        now_ms - srv->perf.last_telemetry_push_ms < SH_SRV_TELEMETRY_PUSH_MS) {
        return;
    }
    srv->perf.last_telemetry_push_ms = now_ms;

    int64_t age = now_ms - srv->perf.sampled_at_ms;
    if (age < 0) age = 0;
    if (age > SH_SRV_TELEMETRY_STALE_MS) age = SH_SRV_TELEMETRY_STALE_MS;
    const char *lstate = srv_is_valid_load_state(srv->perf.load_state) ? srv->perf.load_state : "normal";

    char req[512];
    int n = snprintf(
        req, sizeof(req),
        "{\"method\":\"node.telemetry\",\"nodeId\":\"%s\",\"loadState\":\"%s\","
        "\"windowMs\":%d,\"ageMs\":%d,\"cpuPercent\":%.1f,\"rssMiB\":%.1f,"
        "\"heapMiB\":%.1f,\"eluPercent\":%.1f,\"p95Ms\":%.1f,\"p99Ms\":%.1f,"
        "\"activeMatches\":%u}",
        srv->node_id, lstate,
        srv->perf.window_ms, (int32_t)age,
        srv->perf.cpu_percent, srv->perf.rss_mib, srv->perf.heap_mib,
        srv->perf.elu_percent, srv->perf.p95_ms, srv->perf.p99_ms,
        srv->active_matches);
    if (n <= 0 || (size_t)n >= sizeof(req)) return;

    char resp[128];
    ShClusterRpcResponse rresp;
    (void)sh_cluster_rpc_call(
        srv->coord_host, srv->coord_port, "/_cluster/rpc",
        &srv->coord_rpc_auth, req, (size_t)n, 300, resp, sizeof(resp), &rresp);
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
        case SH_LOBBY_OK:                      return "OK";
        case SH_LOBBY_ERR_BAD_MSG:             return "BAD_MSG";
        case SH_LOBBY_ERR_NOT_FOUND:           return "ROOM_NOT_FOUND";
        case SH_LOBBY_ERR_NOT_IN_ROOM:         return "NOT_IN_ROOM";
        case SH_LOBBY_ERR_NOT_HOST:            return "NOT_HOST";
        case SH_LOBBY_ERR_ROOM_FULL:           return "ROOM_FULL";
        case SH_LOBBY_ERR_ROOM_STARTED:        return "ROOM_STARTED";
        case SH_LOBBY_ERR_QUEUED:              return "QUEUED";
        case SH_LOBBY_ERR_NOT_READY:           return "NOT_READY";
        case SH_LOBBY_ERR_SPECTATOR:           return "SPECTATOR";
        case SH_LOBBY_ERR_BAD_TARGET:          return "BAD_TARGET";
        case SH_LOBBY_ERR_LIMIT:               return "LIMIT";
        case SH_LOBBY_ERR_RATE:                return "RATE";
        case SH_LOBBY_ERR_MAINTENANCE:         return "MAINTENANCE";
        case SH_LOBBY_ERR_SERVER_FULL:         return "SERVER_FULL";
        case SH_LOBBY_ERR_ROOM_CODE_TAKEN:     return "ROOM_CODE_TAKEN";
        case SH_LOBBY_ERR_WRONG_PHASE:         return "WRONG_PHASE";
        case SH_LOBBY_ERR_CONTENT_NOT_READY:   return "CONTENT_NOT_READY";
        case SH_LOBBY_ERR_NO_NODE:             return "NO_NODE";
        case SH_LOBBY_ERR_ALREADY:             return "ALREADY";
        case SH_LOBBY_ERR_VERSION_UNKNOWN:     return "VERSION_UNKNOWN";
        case SH_LOBBY_ERR_VERSION_UNSUPPORTED: return "VERSION_UNSUPPORTED";
        case SH_LOBBY_ERR_VERSION_VOTE:        return "VERSION_VOTE";
        case SH_LOBBY_ERR_PLUGIN_UNKNOWN:      return "PLUGIN_UNKNOWN";
        default:                               return "INTERNAL";
    }
}

static bool js_parse_mul_x100_tok(const uint8_t *v, size_t vl, uint16_t *out) {
    if (!v || !out || vl == 0u || vl > 16u) return false;
    char tmp[24];
    memcpy(tmp, v, vl);
    tmp[vl] = '\0';
    char *end = NULL;
    double d = strtod(tmp, &end);
    if (end != tmp + vl || d <= 0.0 || d > 1000.0) return false;
    if (d <= 10.0) {
        *out = (uint16_t)(d * 100.0 + 0.5);
    } else {
        *out = (uint16_t)(d + 0.5);
    }
    return true;
}

static bool parse_enemy_hp_plan_arr(
    const uint8_t *arr, size_t alen,
    ShEnemyHpSeg *out, uint8_t *out_len)
{
    if (!arr || alen < 2u || arr[0] != '[' || !out || !out_len) return false;
    uint8_t n = 0u;
    size_t pos = js_skip_ws(arr, alen, 1u);
    while (pos < alen && arr[pos] != ']') {
        if (n >= SH_MAX_HP_PLAN_SEGS) return false;
        size_t ve = js_skip_value(arr, alen, pos);
        if (ve == SIZE_MAX) return false;
        const uint8_t *seg = arr + pos;
        size_t slen = ve - pos;
        if (slen < 2u || seg[0] != '[') return false;
        size_t sp = js_skip_ws(seg, slen, 1u);
        size_t f_end = js_skip_value(seg, slen, sp);
        if (f_end == SIZE_MAX) return false;
        int64_t from_r = 0;
        if (!js_parse_i64(seg + sp, f_end - sp, &from_r) || from_r < 1 || from_r > 20) return false;
        sp = js_skip_ws(seg, slen, f_end);
        if (sp >= slen || seg[sp] != ',') return false;
        sp = js_skip_ws(seg, slen, sp + 1u);
        size_t m_end = js_skip_value(seg, slen, sp);
        if (m_end == SIZE_MAX) return false;
        uint16_t mul_x100 = 0u;
        if (!js_parse_mul_x100_tok(seg + sp, m_end - sp, &mul_x100)) return false;
        sp = js_skip_ws(seg, slen, m_end);
        if (sp >= slen || seg[sp] != ']') return false;
        out[n].from_round = (uint8_t)from_r;
        out[n].mul_x100 = mul_x100;
        n++;
        pos = js_skip_ws(arr, alen, ve);
        if (pos < alen && arr[pos] == ',') pos = js_skip_ws(arr, alen, pos + 1u);
    }
    if (!sh_exp_valid_hp_plan(out, n)) return false;
    *out_len = n;
    return true;
}

static bool parse_experimental_obj(
    const uint8_t *obj, size_t len,
    uint32_t *exp_flags, uint8_t *capacity,
    uint16_t *hp_mul, uint16_t *atk_mul,
    ShEnemyHpSeg *hp_plan, uint8_t *hp_plan_len)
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

    if (hp_plan && hp_plan_len) {
        *hp_plan_len = 0u;
        const uint8_t *pv = NULL;
        size_t pl = 0u;
        if (js_find_field(obj, len, "enemyHpPlan", &pv, &pl)) {
            if (!(pl == 4u && memcmp(pv, "null", 4u) == 0)) {
                ShEnemyHpSeg raw[SH_MAX_HP_PLAN_SEGS];
                memset(raw, 0, sizeof(raw));
                uint8_t raw_len = 0u;
                if (!parse_enemy_hp_plan_arr(pv, pl, raw, &raw_len)) {
                    return false;
                }
                uint16_t flat_mul = hp_mul ? *hp_mul : 100u;
                uint8_t clen = sh_exp_canonical_hp_plan(raw, raw_len, hp_plan, &flat_mul);
                if (clen >= 2u) {
                    *hp_plan_len = clen;
                    if (hp_mul) *hp_mul = 100u;
                } else {
                    *hp_plan_len = 0u;
                    if (hp_mul) *hp_mul = flat_mul;
                }
            }
        }
    }
    return true;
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
    if (!code || !code[0]) code = "INTERNAL";
    if (strncmp(code, "ERR.", 4) == 0) code += 4;
    char esc_msg[256];
    char esc_det[256];
    const char *ui_msg = (strcmp(code, "MAINTENANCE") == 0)
        ? "\xe6\x9c\x8d\xe5\x8a\xa1\xe5\x99\xa8\xe5\x8d\xb3\xe5\xb0\x86\xe7\xbb\xb4\xe6\x8a\xa4\xef\xbc\x8c\xe6\x9a\x82\xe5\x81\x9c\xe5\xbc\x80\xe5\x90\xaf\xe6\x96\xb0\xe7\x9a\x84\xe6\xa8\xa1\xe6\x8b\x9f"
        : ((msg && msg[0]) ? msg : code);
    json_escape_str(esc_msg, sizeof(esc_msg), ui_msg);
    json_escape_str(esc_det, sizeof(esc_det), (msg && msg[0]) ? msg : code);
    char buf[768];
    int n = 0;
    if (insp && insp->has_rid && insp->rid_raw_len > 0u && insp->rid_raw_len < 64u) {
        n = snprintf(buf, sizeof(buf),
                     "{\"t\":\"error\",\"code\":\"%s\",\"msg\":\"%s\",\"detail\":\"%s\",\"rid\":%.*s}",
                     code, esc_msg, esc_det,
                     (int)insp->rid_raw_len, (const char *)insp->rid_raw_ptr);
    } else {
        n = snprintf(buf, sizeof(buf),
                     "{\"t\":\"error\",\"code\":\"%s\",\"msg\":\"%s\",\"detail\":\"%s\"}",
                     code, esc_msg, esc_det);
    }
    if (n > 0 && (size_t)n < sizeof(buf)) {
        (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)buf, (size_t)n, false);
    }
}

static void send_ok_json(
    ShServer *srv, int32_t idx, uint32_t match_id, const ShFrameInspect *insp)
{
    char buf[256];
    int n = 0;
    if (match_id > 0u) {
        if (insp && insp->has_rid && insp->rid_raw_len > 0u && insp->rid_raw_len < 64u) {
            n = snprintf(buf, sizeof(buf),
                         "{\"t\":\"ok\",\"matchId\":%u,\"rid\":%.*s}",
                         match_id, (int)insp->rid_raw_len, (const char *)insp->rid_raw_ptr);
        } else {
            n = snprintf(buf, sizeof(buf), "{\"t\":\"ok\",\"matchId\":%u}", match_id);
        }
    } else {
        if (insp && insp->has_rid && insp->rid_raw_len > 0u && insp->rid_raw_len < 64u) {
            n = snprintf(buf, sizeof(buf),
                         "{\"t\":\"ok\",\"rid\":%.*s}",
                         (int)insp->rid_raw_len, (const char *)insp->rid_raw_ptr);
        } else {
            n = snprintf(buf, sizeof(buf), "{\"t\":\"ok\"}");
        }
    }
    if (n > 0 && (size_t)n < sizeof(buf)) {
        (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)buf, (size_t)n, false);
    }
}

static const char *live_err_code(ShLiveErr err) {
    switch (err) {
        case SH_LIVE_OK:                return "OK";
        case SH_LIVE_ERR_INVALID_ARG:   return "BAD_MSG";
        case SH_LIVE_ERR_INVALID_SEAT:  return "BAD_TARGET";
        case SH_LIVE_ERR_ELIMINATED:    return "ELIMINATED";
        case SH_LIVE_ERR_BAD_SLOT:      return "BAD_TARGET";
        case SH_LIVE_ERR_SOLD_OUT:      return "SOLD_OUT";
        case SH_LIVE_ERR_NO_GOLD:       return "NO_FUNDS";
        case SH_LIVE_ERR_HAND_FULL:     return "HAND_FULL";
        case SH_LIVE_ERR_MAX_LEVEL:     return "MAX_LEVEL";
        case SH_LIVE_ERR_BAD_TARGET:    return "BAD_TARGET";
        case SH_LIVE_ERR_ILLEGAL_TILE:  return "BAD_TILE";
        case SH_LIVE_ERR_DEPLOY_CAP:    return "BOARD_FULL";
        case SH_LIVE_ERR_WRONG_PHASE:   return "WRONG_PHASE";
        case SH_LIVE_ERR_BAD_CMD:       return "BAD_MSG";
        case SH_LIVE_ERR_BAD_JSON:      return "BAD_MSG";
        case SH_LIVE_ERR_EQUIP_FULL:    return "BAD_TARGET";
        default:                        return "INTERNAL";
    }
}

/* =========================================================================
 * Part 5B: Shared Immutable GameData, Synthetic Fallback & Live Match Runtime
 * ========================================================================= */

static const char *const SH_SRV_SYNTH_STAGE_ROWS[SH_ROWS] = {
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXErrrrrrrSXXXXXXXXXX",
    "XXrrrrrrrrSXXXXXXXXXX",
    "XXrrrrrrrrSXXXXXXXXXX",
    "XXrrrrrrrrSXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX",
    "XXXXXXXXXXXXXXXXXXXXX"
};

static const int32_t SH_SRV_MELEE_RANGE[4] = { 0, 0, 0, 1 };
static const int32_t SH_SRV_RANGED_RANGE[16] = {
    0, 0, 0, 1, 0, 2, 0, 3, -1, 1, 1, 1, -1, 2, 1, 2
};

static ShWaveTemplate *srv_build_synth_wave(bool is_boss) {
    ShSpawnEntry entries[16];
    memset(entries, 0, sizeof(entries));
    int32_t n = 0;

    int32_t count = is_boss ? 2 : 4;
    for (int32_t i = 0; i < count; i++) {
        ShSpawnEntry *se = &entries[n++];
        se->time = 0.4 + (double)i * 0.9;
        se->player_idx = 0;
        se->def_id = 2000 + (i % 2);
        se->x = (double)SH_BOARD_C1;
        se->y = (double)(SH_BOARD_R0 + (i % 4));
        se->motion = SH_MOTION_GROUND;
        se->is_boss = false;
        se->precounted = true;
        se->block_weight = 1;
        se->lpr = 1;
        se->base.max_hp = 450.0;
        se->base.atk = 85.0;
        se->base.def = 30.0;
        se->base.res = 5.0;
        se->base.aspd = 100.0;
        se->base.bat = 1.6;
        se->base.move_speed = 1.1;
        se->base.melee_apply = true;
        se->base.rank = SH_RANK_NORMAL;
        se->profile.dmg_type = SH_DMG_PHYS;
        se->profile.max_targets = 1;
        se->profile.multi_hit = 1;
        se->profile.dmg_mul = 1.0;
        se->profile.splash_mul = 1.0;
        se->profile.elem_id = -1;
        se->route.allow_diagonal = true;
        se->route.leg_count = 1;
        se->route.legs[0].type = SH_LEG_MOVE;
        se->route.legs[0].r = SH_BOARD_R0;
        se->route.legs[0].c = SH_BOARD_C0;
    }

    if (is_boss) {
        ShSpawnEntry *boss = &entries[n++];
        boss->time = 1.2;
        boss->player_idx = 0;
        boss->def_id = 2999;
        boss->x = (double)SH_BOARD_C1;
        boss->y = (double)(SH_BOARD_R0 + 1);
        boss->motion = SH_MOTION_GROUND;
        boss->is_boss = true;
        boss->precounted = true;
        boss->block_weight = 2;
        boss->lpr = 5;
        boss->base.max_hp = 6000.0;
        boss->base.atk = 180.0;
        boss->base.def = 80.0;
        boss->base.res = 10.0;
        boss->base.aspd = 100.0;
        boss->base.bat = 2.0;
        boss->base.move_speed = 0.65;
        boss->base.melee_apply = true;
        boss->base.rank = SH_RANK_BOSS;
        boss->profile.dmg_type = SH_DMG_PHYS;
        boss->profile.max_targets = 1;
        boss->profile.multi_hit = 1;
        boss->profile.dmg_mul = 1.0;
        boss->profile.splash_mul = 1.0;
        boss->profile.elem_id = -1;
        boss->route.allow_diagonal = true;
        boss->route.leg_count = 1;
        boss->route.legs[0].type = SH_LEG_MOVE;
        boss->route.legs[0].r = SH_BOARD_R0;
        boss->route.legs[0].c = SH_BOARD_C0;
    }

    return sh_wave_template_create(entries, n);
}

static bool srv_is_kitted_cb(const void *ctx, const char *char_id) {
    (void)ctx;
    return sh_settings_is_kitted_char(char_id);
}

static const ShSettingsCatalog *srv_settings_cat_for(ShServer *srv, const ShRoom *r) {
    if (!srv) return NULL;
    const char *ver = (r && r->version_str[0]) ? r->version_str
                    : (srv->versions ? sh_versions_default_id(srv->versions) : SH_DEFAULT_VERSION_ID);
    uint32_t slot = 0u;
    const char *vdir = srv->has_data_root ? srv->data_root : srv->cfg.data_dir;
    if (srv->versions) {
        static const char *const k_ids[SH_OFFICIAL_VERSION_COUNT] = {
            "act2autochess", "act2autochess@V2_1", "act1autochess",
            "act1autochess@V1_1", "act3autochess@V3_1"
        };
        for (uint32_t i = 0; i < SH_OFFICIAL_VERSION_COUNT; i++) {
            if (strcmp(ver, k_ids[i]) == 0) { slot = i; break; }
        }
        const ShVersionEntry *ve = sh_versions_find(srv->versions, ver);
        if (ve && ve->abs_dir[0]) vdir = ve->abs_dir;
    }
    if (!srv->settings_cats[slot] && vdir && vdir[0]) {
        const char *root_data = srv->has_data_root ? srv->data_root : srv->cfg.data_dir;
        srv->settings_cats[slot] = sh_settings_catalog_load(vdir, root_data);
    }
    return srv->settings_cats[slot];
}

static void srv_build_diy_kitted_json(ShServer *srv) {
    free(srv->diy_kitted_json);
    srv->diy_kitted_json = NULL;
    srv->diy_kitted_len = 0u;
    srv->diy_kitted_json = sh_settings_diy_kitted_json_alloc(&srv->diy_kitted_len);
}

static void srv_version_bundle_destroy(ShVersionBundle *vb) {
    if (!vb) return;
    for (int32_t i = 0; i < vb->round_wave_count; i++) {
        if (vb->round_waves[i]) {
            sh_wave_template_destroy(vb->round_waves[i]);
            vb->round_waves[i] = NULL;
        }
    }
    vb->round_wave_count = 0;
    if (vb->boss_wave) {
        sh_wave_template_destroy(vb->boss_wave);
        vb->boss_wave = NULL;
    }
    if (vb->gd) {
        sh_gd_destroy(vb->gd);
        vb->gd = NULL;
    }
    if (vb->rules_catalog) {
        sh_match_rules_catalog_destroy(vb->rules_catalog);
        vb->rules_catalog = NULL;
    }
    free(vb);
}

static void srv_load_config_extras(const char *data_dir, ShMatchCatalog *cat, ShVersionBundle *vb) {
    if (!data_dir || !data_dir[0] || !cat) return;
    char cpath[PATH_MAX];
    int cn = snprintf(cpath, sizeof(cpath), "%s/config.json", data_dir);
    if (cn <= 0 || (size_t)cn >= sizeof(cpath)) return;
    FILE *f = fopen(cpath, "rb");
    if (!f) return;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return; }
    long sz = ftell(f);
    if (sz <= 0 || sz > 2 * 1024 * 1024) { fclose(f); return; }
    rewind(f);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz + 1u);
    if (!buf) { fclose(f); return; }
    size_t nr = fread(buf, 1u, (size_t)sz, f);
    fclose(f);
    buf[nr] = '\0';

    const uint8_t *modes_v = NULL;
    size_t modes_l = 0u;
    if (js_find_field(buf, nr, "modes", &modes_v, &modes_l) && modes_v && modes_l > 2u) {
        const uint8_t *m_v = NULL;
        size_t m_l = 0u;
        if (!js_find_field(modes_v, modes_l, "mode_single_normal", &m_v, &m_l)) {
            (void)js_find_field(modes_v, modes_l, "mode_multi_normal", &m_v, &m_l);
        }
        if (m_v && m_l > 2u) {
            const uint8_t *ss_v = NULL;
            size_t ss_l = 0u;
            if (js_find_field(m_v, m_l, "shopSlots", &ss_v, &ss_l) && ss_v && ss_l > 2u) {
                for (int lv = 1; lv <= SH_MAX_TIERS; lv++) {
                    char lk[4];
                    snprintf(lk, sizeof(lk), "%d", lv);
                    const uint8_t *lv_v = NULL;
                    size_t lv_l = 0u;
                    if (js_find_field(ss_v, ss_l, lk, &lv_v, &lv_l) && lv_v && lv_l > 2u) {
                        int64_t ch = 0, it = 0;
                        if (js_get_i64(lv_v, lv_l, "chess", &ch) && ch >= 1 && ch <= SH_MATCH_SHOP_SLOTS) {
                            cat->shop_chess_by_level[lv] = (uint8_t)ch;
                        }
                        if (js_get_i64(lv_v, lv_l, "item", &it) && it >= 0 && it <= SH_MATCH_SHOP_SLOTS) {
                            cat->shop_item_by_level[lv] = (uint8_t)it;
                        }
                    }
                }
            }
        }
    }
    if (vb) {
        (void)js_get_string(buf, nr, "season", vb->season, sizeof(vb->season));
        const uint8_t *dbl_v = NULL;
        size_t dbl_l = 0u;
        bool has_dbl_map = (js_find_field(buf, nr, "diyBringLimits", &dbl_v, &dbl_l) &&
                            dbl_v && dbl_l > 2u && dbl_v[0] == '{');
        bool has_custom_step = false;
        const uint8_t *tm_v = NULL;
        size_t tm_l = 0u;
        if (js_find_field(buf, nr, "timers", &tm_v, &tm_l) && tm_v && tm_l > 2u) {
            int64_t v = 0;
            if (js_get_i64(tm_v, tm_l, "infoCheck", &v) && v > 0) vb->info_check_ms = v * 1000;
            if (js_get_i64(tm_v, tm_l, "bandDraft", &v) && v > 0) vb->band_draft_ms = v * 1000;
            if (js_get_i64(tm_v, tm_l, "spFirst", &v) && v > 0)   vb->sp_draft_ms   = v * 1000;
            const uint8_t *es_v = NULL;
            size_t es_l = 0u;
            if (js_find_field(tm_v, tm_l, "enterSteps", &es_v, &es_l) && es_v && es_l > 2u && es_v[0] == '[') {
                size_t p = 1u;
                while (p < es_l) {
                    while (p < es_l && (es_v[p] == ' ' || es_v[p] == '\t' || es_v[p] == '\r' || es_v[p] == '\n' || es_v[p] == ',')) p++;
                    if (p >= es_l || es_v[p] == ']') break;
                    if (es_v[p] == '{') {
                        size_t obj_start = p;
                        int depth = 0;
                        bool in_s = false, esc = false;
                        while (p < es_l) {
                            uint8_t ch = es_v[p++];
                            if (in_s) { if (esc) esc = false; else if (ch == '\\') esc = true; else if (ch == '"') in_s = false; }
                            else if (ch == '"') in_s = true;
                            else if (ch == '{') depth++;
                            else if (ch == '}') { if (--depth == 0) break; }
                        }
                        char sname[32] = "";
                        if (js_get_string(es_v + obj_start, p - obj_start, "step", sname, sizeof(sname)) &&
                            strcmp(sname, "CUSTOM_CHECK") == 0) {
                            has_custom_step = true;
                            int64_t ct = 0;
                            if (js_get_i64(es_v + obj_start, p - obj_start, "time", &ct) && ct > 0) {
                                vb->custom_check_ms = ct * 1000;
                            }
                        }
                    } else {
                        p++;
                    }
                }
            }
        }
        vb->has_diy_bring = (has_dbl_map && has_custom_step);
        if (vb->info_check_ms <= 0)   vb->info_check_ms   = 25000;
        if (vb->band_draft_ms <= 0)   vb->band_draft_ms   = 50000;
        if (vb->custom_check_ms <= 0) vb->custom_check_ms = 30000;
        if (vb->sp_draft_ms <= 0)     vb->sp_draft_ms     = 30000;
    }
    free(buf);
}

static ShVersionBundle *srv_version_bundle_build(const ShDataStore *ds, const char *data_dir) {
    if (!ds) return NULL;
    ShVersionBundle *vb = (ShVersionBundle *)calloc(1u, sizeof(ShVersionBundle));
    if (!vb) return NULL;

    sh_match_catalog_default(&vb->catalog);
    srv_load_config_extras(data_dir, &vb->catalog, vb);
    for (int32_t i = 0; i < SH_MAX_CHESS_DEFS; i++) vb->chess_def_ids[i] = -1;
    vb->ds = ds;
    vb->data_dir = data_dir;
    vb->rules_catalog = data_dir ? sh_match_rules_catalog_load_dir(data_dir) : sh_match_rules_catalog_create_default();
    vb->gd = sh_gd_create(ds->chess_count > 64 ? ds->chess_count : 64);
    if (!vb->gd) {
        srv_version_bundle_destroy(vb);
        return NULL;
    }

    if (ds->config.refresh_price > 0)    vb->catalog.refresh_price = ds->config.refresh_price;
    if (ds->config.default_start_lp > 0) vb->catalog.default_hp = ds->config.default_start_lp;
    if (ds->config.deploy_cap > 0)       vb->catalog.default_deploy_cap = ds->config.deploy_cap;
    vb->catalog.xp_cost = 0;
    vb->catalog.xp_per_buy = 0;
    memset(vb->catalog.xp_to_level, 0, sizeof(vb->catalog.xp_to_level));

    int32_t nb = ds->bond_count;
    if (nb > SH_MATCH_MAX_BONDS) nb = SH_MATCH_MAX_BONDS;
    vb->catalog.num_bonds = nb;
    for (int32_t b = 0; b < nb; b++) {
        const ShDataBondDef *sb = &ds->bonds[b];
        vb->bond_id_ptrs[b] = sb->bond_id;
        ShBondDef *db = &vb->catalog.bonds[b];
        db->is_core = sb->is_core ? 1u : 0u;
        int32_t w = sb->weight > 0 ? sb->weight : 1;
        db->weight = (uint8_t)(w > 255 ? 255 : w);
        db->count_mode = sb->counts_golden_only
                             ? SH_BOND_MODE_BOARD_ALL_ELITE
                             : (sb->counts_hand ? SH_BOND_MODE_BOARD_AND_DECK : SH_BOND_MODE_BOARD);
        int32_t tc = sb->threshold_count;
        if (tc > 4) tc = 4;
        db->threshold_cnt = (uint8_t)tc;
        for (int32_t t = 0; t < tc; t++) {
            int32_t tv = sb->thresholds[t] > 0 ? sb->thresholds[t] : 2;
            db->thresholds[t] = (uint8_t)(tv > 255 ? 255 : tv);
        }
    }

    vb->catalog.num_chess = 0;
    for (int32_t i = 0; i < ds->chess_count; i++) {
        const ShDataChessDef *ch = &ds->chess[i];
        ShUnitDefEntry ue;
        memset(&ue, 0, sizeof(ue));
        ue.def_id = i + 1;
        snprintf(ue.id_str, sizeof(ue.id_str), "%s", ch->chess_id);
        ue.base = ch->base;
        ue.profile = ch->profile;
        ue.skill = ch->skill;
        int32_t rc = ch->rel_range_count;
        if (rc > SH_MAX_RANGE_CELLS) rc = SH_MAX_RANGE_CELLS;
        if (rc > 0) memcpy(ue.rel_range_rc, ch->rel_range_rc, (size_t)(rc * 2) * sizeof(int32_t));
        ue.rel_range_count = rc;
        int32_t tier = (ch->tier >= 1 && ch->tier <= SH_MAX_TIERS) ? ch->tier : 1;
        ue.tier = (uint8_t)tier;
        int32_t pc = ch->pool_copies > 0 ? ch->pool_copies : 12;
        if (pc > 255) pc = 255;
        ue.pool_copies = (uint8_t)pc;
        ue.bond_count = 0;
        for (int32_t b = 0; b < ch->bond_count && ue.bond_count < SH_UNIT_MAX_BONDS; b++) {
            int32_t bidx = sh_data_find_bond(ds, ch->bond_ids[b]);
            if (bidx >= 0 && bidx < vb->catalog.num_bonds) {
                ue.bond_ids[ue.bond_count++] = (uint8_t)bidx;
            }
        }
        int32_t did = sh_gd_register_unit(vb->gd, &ue);
        if (!ch->is_golden && !ch->is_diy && ch->visible && ch->pool_copies > 0 &&
            vb->catalog.num_chess < SH_MAX_CHESS_DEFS) {
            int32_t ci = vb->catalog.num_chess++;
            ShChessDef *mc = &vb->catalog.chess[ci];
            memset(mc, 0, sizeof(*mc));
            mc->tier = ue.tier;
            int32_t price = ch->price > 0 ? ch->price : tier;
            if (price > 255) price = 255;
            mc->price = (uint8_t)price;
            mc->sell_price = 1u;
            mc->elite_sell = 1u;
            mc->pool_copies = ue.pool_copies;
            mc->merge_count = (strcmp(ch->chess_id, "chess_char_2_11_a") == 0) ? 2u : 3u;
            mc->position = ch->position_ground ? 0u : 1u;
            mc->bond_count = ue.bond_count;
            for (uint8_t b = 0; b < ue.bond_count; b++) mc->bonds[b] = ue.bond_ids[b];
            vb->chess_def_ids[ci] = did;
        }
    }
    vb->has_chess_def_ids = (vb->catalog.num_chess > 0);

    if (ds->item_count > 0) {
        int32_t ni = ds->item_count < SH_MAX_ITEM_DEFS ? ds->item_count : SH_MAX_ITEM_DEFS;
        int32_t base_caps[SH_MAX_ITEM_DEFS];
        uint8_t tiers[SH_MAX_ITEM_DEFS];
        uint8_t is_gold[SH_MAX_ITEM_DEFS];
        int16_t base_idx[SH_MAX_ITEM_DEFS];
        int16_t give_bond[SH_MAX_ITEM_DEFS];
        uint8_t shop_elig[SH_MAX_ITEM_DEFS];
        for (int32_t i = 0; i < ni; i++) {
            const ShItemDef *it = &ds->items[i];
            vb->item_id_ptrs[i] = it->id;
            int32_t t = (it->tier >= 1 && it->tier <= SH_MAX_TIERS) ? it->tier : 1;
            tiers[i] = (uint8_t)t;
            int32_t icap = ds->config.item_pool_copies_by_tier[t];
            base_caps[i] = (icap > 0) ? icap : 6;
            is_gold[i] = it->is_golden ? 1u : 0u;
            int32_t bidx = it->base_id[0] ? sh_data_find_item(ds, it->base_id) : i;
            base_idx[i] = (int16_t)((bidx >= 0 && bidx < ni) ? bidx : i);
            int32_t gb = it->give_bond_id[0] ? sh_data_find_bond(ds, it->give_bond_id) : -1;
            give_bond[i] = (int16_t)((gb >= 0 && gb < SH_MATCH_MAX_BONDS) ? gb : -1);
            shop_elig[i] = (!it->hide_in_shop && !it->is_golden) ? 1u : 0u;
            int32_t iprice = it->price > 0 ? it->price : 2;
            vb->catalog.item_prices[i] = (uint8_t)(iprice > 255 ? 255 : iprice);
        }
        if (sh_item_pool_init(&vb->init_item_pool, ni, base_caps, tiers,
                              is_gold, base_idx, give_bond, shop_elig, 1.0)) {
            vb->has_item_pool = true;
        }
    }

    int32_t nbands = ds->band_count;
    if (nbands > SH_DATA_MAX_BANDS) nbands = SH_DATA_MAX_BANDS;
    for (int32_t i = 0; i < nbands; i++) vb->band_id_ptrs[i] = ds->bands[i].band_id;

    if (vb->season[0] != '\0') {
        size_t slen = strlen(vb->season);
        for (int32_t i = 0; i < ds->stage_count && vb->active_stage_count < SH_DATA_MAX_STAGES; i++) {
            if (ds->stages[i].active && strncmp(ds->stages[i].id, vb->season, slen) == 0) {
                vb->active_stage_idxs[vb->active_stage_count++] = i;
            }
        }
    }
    if (vb->active_stage_count == 0) {
        for (int32_t i = 0; i < ds->stage_count && vb->active_stage_count < SH_DATA_MAX_STAGES; i++) {
            if (ds->stages[i].active) vb->active_stage_idxs[vb->active_stage_count++] = i;
        }
    }
    if (vb->active_stage_count == 0 && ds->stage_count > 0) {
        vb->active_stage_idxs[vb->active_stage_count++] = 0;
    }
    if (vb->active_stage_count > 0) vb->default_grid = &ds->stages[vb->active_stage_idxs[0]].grid;

    for (int32_t i = 0; i < ds->wave_count; i++) {
        const ShWaveDef *wd = &ds->waves[i];
        if (wd->spawn_count <= 0 || wd->route_count <= 0 || wd->solo) continue;
        if (strstr(wd->id, "_tr") != NULL) continue;
        if (wd->kind == SH_BATTLE_NORMAL && vb->round_wave_count < SH_SRV_MAX_ROUND_WAVES) {
            ShWaveTemplate *wt = sh_data_build_wave_template(ds, i, 0, 1.0, 1.0);
            if (wt) vb->round_waves[vb->round_wave_count++] = wt;
        } else if (wd->kind == SH_BATTLE_BOSS && !vb->boss_wave) {
            vb->boss_wave = sh_data_build_wave_template(ds, i, 0, 1.0, 1.0);
        }
    }
    vb->loaded = true;
    return vb;
}

static const ShVersionBundle *srv_get_version_bundle(ShServer *srv, const char *version_id) {
    if (!srv || !srv->versions || !version_id || !version_id[0]) return NULL;
    const ShVersionEntry *ve = sh_versions_find(srv->versions, version_id);
    if (!ve) return NULL;
    static const char *const k_vids[SH_OFFICIAL_VERSION_COUNT] = {
        "act2autochess", "act2autochess@V2_1", "act1autochess", "act1autochess@V1_1", "act3autochess@V3_1"
    };
    int32_t vidx = -1;
    for (uint32_t i = 0u; i < SH_OFFICIAL_VERSION_COUNT; i++) {
        if (strcmp(k_vids[i], ve->id) == 0) { vidx = (int32_t)i; break; }
    }
    if (vidx < 0 || (uint32_t)vidx >= SH_OFFICIAL_VERSION_COUNT) return NULL;
    if (!srv->ver_bundles[vidx]) {
        ShDataStore *vds = sh_versions_get_ds(srv->versions, ve->id);
        if (!vds) return NULL;
        srv->ver_bundles[vidx] = srv_version_bundle_build(vds, ve->abs_dir[0] ? ve->abs_dir : NULL);
    }
    return srv->ver_bundles[vidx];
}

static void srv_apply_version_to_lcfg(
    ShServer *srv, ShLiveMatchConfig *lcfg, const char *version_str, uint32_t match_id)
{
    const char *vid = (version_str && version_str[0]) ? version_str : SH_DEFAULT_VERSION_ID;
    const ShVersionBundle *vb = srv_get_version_bundle(srv, vid);
    if (vb && vb->loaded) {
        lcfg->catalog = &vb->catalog;
        lcfg->init_item_pool = vb->has_item_pool ? &vb->init_item_pool : NULL;
        lcfg->gd = vb->gd;
        lcfg->chess_def_ids = vb->has_chess_def_ids ? vb->chess_def_ids : NULL;
        if (vb->ds && vb->active_stage_count > 0) {
            int32_t st_idx = vb->active_stage_idxs[match_id % (uint32_t)vb->active_stage_count];
            lcfg->shared_grid = &vb->ds->stages[st_idx].grid;
            lcfg->stage_id = vb->ds->stages[st_idx].id;
        } else {
            lcfg->shared_grid = vb->default_grid ? vb->default_grid : srv->default_grid;
        }
        lcfg->shared_wave = (vb->round_wave_count > 0) ? vb->round_waves[0] : NULL;
        lcfg->boss_wave = vb->boss_wave;
        lcfg->round_waves = (vb->round_wave_count > 0)
                                ? (const ShWaveTemplate *const *)vb->round_waves
                                : NULL;
        lcfg->round_wave_count = vb->round_wave_count;
        lcfg->data_store = (ShDataStore *)vb->ds;
        lcfg->data_dir = vb->data_dir;
        lcfg->rules_catalog = vb->rules_catalog ? vb->rules_catalog : srv->rules_catalog;
        lcfg->has_diy_bring = vb->has_diy_bring;
        if (vb->info_check_ms > 0)   lcfg->info_check_ms   = vb->info_check_ms;
        if (vb->band_draft_ms > 0)   lcfg->band_draft_ms   = vb->band_draft_ms;
        if (vb->custom_check_ms > 0) lcfg->custom_check_ms = vb->custom_check_ms;
        if (vb->sp_draft_ms > 0)     lcfg->sp_draft_ms     = vb->sp_draft_ms;
        lcfg->prep_ms = 65000;
        if (vb->ds) {
            if (vb->has_item_pool)         lcfg->item_id_strs = vb->item_id_ptrs;
            if (vb->catalog.num_bonds > 0) lcfg->bond_id_strs = vb->bond_id_ptrs;
            if (vb->ds->band_count > 0) {
                lcfg->num_bands = vb->ds->band_count;
                lcfg->band_id_strs = vb->band_id_ptrs;
            }
        }
    } else {
        lcfg->catalog = &srv->catalog;
        lcfg->init_item_pool = srv->has_item_pool ? &srv->init_item_pool : NULL;
        lcfg->gd = srv->gd;
        lcfg->chess_def_ids = srv->has_chess_def_ids ? srv->chess_def_ids : NULL;
        if (srv->ds && srv->active_stage_count > 0) {
            int32_t st_idx = srv->active_stage_idxs[match_id % (uint32_t)srv->active_stage_count];
            lcfg->shared_grid = &srv->ds->stages[st_idx].grid;
            lcfg->stage_id = srv->ds->stages[st_idx].id;
        } else {
            lcfg->shared_grid = srv->default_grid;
        }
        lcfg->shared_wave = (srv->round_wave_count > 0) ? srv->round_waves[0] : NULL;
        lcfg->boss_wave = srv->boss_wave;
        lcfg->round_waves = (srv->round_wave_count > 0)
                                ? (const ShWaveTemplate *const *)srv->round_waves
                                : NULL;
        lcfg->round_wave_count = srv->round_wave_count;
        lcfg->data_store = srv->ds;
        lcfg->data_dir = (srv->cfg.data_dir && srv->cfg.data_dir[0]) ? srv->cfg.data_dir
                       : (srv->has_data_root ? srv->data_root : NULL);
        lcfg->rules_catalog = srv->rules_catalog;
        if (srv->ds) {
            if (srv->has_item_pool)         lcfg->item_id_strs = srv->item_id_ptrs;
            if (srv->catalog.num_bonds > 0) lcfg->bond_id_strs = srv->bond_id_ptrs;
            if (srv->ds->band_count > 0) {
                lcfg->num_bands = srv->ds->band_count;
                lcfg->band_id_strs = srv->band_id_ptrs;
            }
        }
    }
    lcfg->version_str = vid;
    lcfg->cs_str = srv->versions ? sh_versions_cs_of(srv->versions, vid) : SH_LOBBY_VANILLA_CS;
}

static bool srv_init_game_data(ShServer *srv) {
    sh_match_catalog_default(&srv->catalog);
    for (int32_t i = 0; i < SH_MAX_CHESS_DEFS; i++) {
        srv->chess_def_ids[i] = -1;
    }
    srv->has_chess_def_ids = false;
    srv->has_item_pool = false;
    srv->active_stage_count = 0;
    srv->round_wave_count = 0;
    srv->boss_wave = NULL;
    srv->default_grid = NULL;

    const char *load_data_dir = NULL;
    if (srv->cfg.data_dir && srv->cfg.data_dir[0]) {
        load_data_dir = srv->cfg.data_dir;
    } else if (srv->has_data_root) {
        load_data_dir = srv->data_root;
    }

    if (load_data_dir) {
        srv->ds = sh_data_load_dir(load_data_dir);
        if (!srv->ds) {
            if (srv->data_dir_explicit) return false;
            /* Auto-derived <repo_dir>/data lacked full game tables; fall back to synthetic */
        }
    }

    /* Initialize server-shared read-only 277-operator kit registry & full match rules catalog */
    srv->opkit_registry = (ShOpKitRegistry *)calloc(1u, sizeof(ShOpKitRegistry));
    if (srv->opkit_registry) {
        sh_opkit_registry_init(srv->opkit_registry);
        sh_opkits_register_all(srv->opkit_registry);
    }
    srv_build_diy_kitted_json(srv);
    if (load_data_dir && srv->ds) {
        srv->rules_catalog = sh_match_rules_catalog_load_dir(load_data_dir);
    } else {
        srv->rules_catalog = sh_match_rules_catalog_create_default();
    }
    if (srv->ds) {
        const ShDataStore *ds = srv->ds;

        srv->gd = sh_gd_create(ds->chess_count > 64 ? ds->chess_count : 64);
        if (!srv->gd) return false;

        if (ds->config.refresh_price > 0)    srv->catalog.refresh_price = ds->config.refresh_price;
        if (ds->config.default_start_lp > 0) srv->catalog.default_hp = ds->config.default_start_lp;
        if (ds->config.deploy_cap > 0)       srv->catalog.default_deploy_cap = ds->config.deploy_cap;
        /* Official Stronghold Protocol uses direct dynamic upgrade_price (no XP bar) */
        srv->catalog.xp_cost = 0;
        srv->catalog.xp_per_buy = 0;
        memset(srv->catalog.xp_to_level, 0, sizeof(srv->catalog.xp_to_level));

        /* Populate bonds */
        int32_t nb = ds->bond_count;
        if (nb > SH_MATCH_MAX_BONDS) nb = SH_MATCH_MAX_BONDS;
        srv->catalog.num_bonds = nb;
        for (int32_t b = 0; b < nb; b++) {
            const ShDataBondDef *sb = &ds->bonds[b];
            srv->bond_id_ptrs[b] = sb->bond_id;
            ShBondDef *db = &srv->catalog.bonds[b];
            db->is_core = sb->is_core ? 1u : 0u;
            int32_t w = sb->weight > 0 ? sb->weight : 1;
            db->weight = (uint8_t)(w > 255 ? 255 : w);
            db->count_mode = sb->counts_golden_only
                                 ? SH_BOND_MODE_BOARD_ALL_ELITE
                                 : (sb->counts_hand ? SH_BOND_MODE_BOARD_AND_DECK : SH_BOND_MODE_BOARD);
            int32_t tc = sb->threshold_count;
            if (tc > 4) tc = 4;
            db->threshold_cnt = (uint8_t)tc;
            for (int32_t t = 0; t < tc; t++) {
                int32_t tv = sb->thresholds[t] > 0 ? sb->thresholds[t] : 2;
                db->thresholds[t] = (uint8_t)(tv > 255 ? 255 : tv);
            }
        }

        /* Register all chess definitions in ShGameData & shop-eligible base chess in ShMatchCatalog */
        srv->catalog.num_chess = 0;
        for (int32_t i = 0; i < ds->chess_count; i++) {
            const ShDataChessDef *ch = &ds->chess[i];
            ShUnitDefEntry ue;
            memset(&ue, 0, sizeof(ue));
            ue.def_id = i + 1;
            snprintf(ue.id_str, sizeof(ue.id_str), "%s", ch->chess_id);
            ue.base = ch->base;
            ue.profile = ch->profile;
            ue.skill = ch->skill;
            int32_t rc = ch->rel_range_count;
            if (rc > SH_MAX_RANGE_CELLS) rc = SH_MAX_RANGE_CELLS;
            if (rc > 0) {
                memcpy(ue.rel_range_rc, ch->rel_range_rc, (size_t)(rc * 2) * sizeof(int32_t));
            }
            ue.rel_range_count = rc;
            int32_t tier = (ch->tier >= 1 && ch->tier <= SH_MAX_TIERS) ? ch->tier : 1;
            ue.tier = (uint8_t)tier;
            int32_t pc = ch->pool_copies > 0 ? ch->pool_copies : 12;
            if (pc > 255) pc = 255;
            ue.pool_copies = (uint8_t)pc;
            ue.bond_count = 0;
            for (int32_t b = 0; b < ch->bond_count && ue.bond_count < SH_UNIT_MAX_BONDS; b++) {
                int32_t bidx = sh_data_find_bond(ds, ch->bond_ids[b]);
                if (bidx >= 0 && bidx < srv->catalog.num_bonds) {
                    ue.bond_ids[ue.bond_count++] = (uint8_t)bidx;
                }
            }

            int32_t did = sh_gd_register_unit(srv->gd, &ue);
            if (!ch->is_golden && !ch->is_diy && ch->visible && ch->pool_copies > 0 &&
                srv->catalog.num_chess < SH_MAX_CHESS_DEFS) {
                int32_t ci = srv->catalog.num_chess++;
                ShChessDef *mc = &srv->catalog.chess[ci];
                memset(mc, 0, sizeof(*mc));
                mc->tier = ue.tier;
                int32_t price = ch->price > 0 ? ch->price : tier;
                if (price > 255) price = 255;
                mc->price = (uint8_t)price;
                mc->sell_price = 1u;
                mc->elite_sell = 1u;
                mc->pool_copies = ue.pool_copies;
                mc->merge_count = (strcmp(ch->chess_id, "chess_char_2_11_a") == 0) ? 2u : 3u;
                mc->position = ch->position_ground ? 0u : 1u;
                mc->bond_count = ue.bond_count;
                for (uint8_t b = 0; b < ue.bond_count; b++) {
                    mc->bonds[b] = ue.bond_ids[b];
                }
                srv->chess_def_ids[ci] = did;
            }
        }
        srv->has_chess_def_ids = (srv->catalog.num_chess > 0);

        /* Populate shared item pool if items are present */
        if (ds->item_count > 0) {
            int32_t ni = ds->item_count < SH_MAX_ITEM_DEFS ? ds->item_count : SH_MAX_ITEM_DEFS;
            int32_t base_caps[SH_MAX_ITEM_DEFS];
            uint8_t tiers[SH_MAX_ITEM_DEFS];
            uint8_t is_gold[SH_MAX_ITEM_DEFS];
            int16_t base_idx[SH_MAX_ITEM_DEFS];
            int16_t give_bond[SH_MAX_ITEM_DEFS];
            uint8_t shop_elig[SH_MAX_ITEM_DEFS];

            for (int32_t i = 0; i < ni; i++) {
                const ShItemDef *it = &ds->items[i];
                srv->item_id_ptrs[i] = it->id;
                int32_t t = (it->tier >= 1 && it->tier <= SH_MAX_TIERS) ? it->tier : 1;
                tiers[i] = (uint8_t)t;
                int32_t icap = ds->config.item_pool_copies_by_tier[t];
                base_caps[i] = (icap > 0) ? icap : 6;
                is_gold[i] = it->is_golden ? 1u : 0u;
                int32_t bidx = it->base_id[0] ? sh_data_find_item(ds, it->base_id) : i;
                base_idx[i] = (int16_t)((bidx >= 0 && bidx < ni) ? bidx : i);
                int32_t gb = it->give_bond_id[0] ? sh_data_find_bond(ds, it->give_bond_id) : -1;
                give_bond[i] = (int16_t)((gb >= 0 && gb < SH_MATCH_MAX_BONDS) ? gb : -1);
                shop_elig[i] = (!it->hide_in_shop && !it->is_golden) ? 1u : 0u;
                int32_t iprice = it->price > 0 ? it->price : 2;
                srv->catalog.item_prices[i] = (uint8_t)(iprice > 255 ? 255 : iprice);
            }
            if (sh_item_pool_init(&srv->init_item_pool, ni, base_caps, tiers,
                                  is_gold, base_idx, give_bond, shop_elig, 1.0)) {
                srv->has_item_pool = true;
            }
        }

        /* Populate real band ID string table */
        int32_t nbands = ds->band_count;
        if (nbands > SH_DATA_MAX_BANDS) nbands = SH_DATA_MAX_BANDS;
        for (int32_t i = 0; i < nbands; i++) {
            srv->band_id_ptrs[i] = ds->bands[i].band_id;
        }

        /* Collect prewarmed active stage grids */
        for (int32_t i = 0; i < ds->stage_count && srv->active_stage_count < SH_DATA_MAX_STAGES; i++) {
            if (ds->stages[i].active) {
                srv->active_stage_idxs[srv->active_stage_count++] = i;
            }
        }
        if (srv->active_stage_count == 0 && ds->stage_count > 0) {
            srv->active_stage_idxs[srv->active_stage_count++] = 0;
        }
        if (srv->active_stage_count > 0) {
            srv->default_grid = &ds->stages[srv->active_stage_idxs[0]].grid;
        }

        /* Precompile shared normal round waves and boss wave */
        for (int32_t i = 0; i < ds->wave_count; i++) {
            const ShWaveDef *wd = &ds->waves[i];
            if (wd->spawn_count <= 0 || wd->route_count <= 0 || wd->solo) continue;
            if (wd->kind == SH_BATTLE_NORMAL && srv->round_wave_count < SH_SRV_MAX_ROUND_WAVES) {
                ShWaveTemplate *wt = sh_data_build_wave_template(ds, i, 0, 1.0, 1.0);
                if (wt) srv->round_waves[srv->round_wave_count++] = wt;
            } else if (wd->kind == SH_BATTLE_BOSS && !srv->boss_wave) {
                srv->boss_wave = sh_data_build_wave_template(ds, i, 0, 1.0, 1.0);
            }
        }
        return true;
    }

    /* Built-in synthetic default chess / stage / wave table (zero external files needed) */
    srv->gd = sh_gd_create(32);
    if (!srv->gd) return false;

    srv->catalog.num_bonds = 4;
    for (int32_t b = 0; b < 4; b++) {
        ShBondDef *bd = &srv->catalog.bonds[b];
        bd->is_core = (b < 2) ? 1u : 0u;
        bd->weight = 1u;
        bd->count_mode = SH_BOND_MODE_BOARD;
        bd->threshold_cnt = 2u;
        bd->thresholds[0] = 2u;
        bd->thresholds[1] = 4u;
    }

    srv->catalog.num_chess = 12;
    for (int32_t i = 0; i < 12; i++) {
        int32_t tier = (i / 2) + 1;
        bool ranged = (i % 2) == 1;
        uint8_t price = (uint8_t)(tier == 1 ? 2 : tier);
        uint8_t copies = (uint8_t)(tier <= 2 ? 18 : (tier <= 4 ? 14 : 10));

        ShChessDef *mc = &srv->catalog.chess[i];
        memset(mc, 0, sizeof(*mc));
        mc->tier = (uint8_t)tier;
        mc->price = price;
        mc->sell_price = (price > 1u) ? (uint8_t)(price - 1u) : 1u;
        mc->elite_sell = (uint8_t)(price * 2u);
        mc->pool_copies = copies;
        mc->merge_count = 3u;
        mc->position = ranged ? 1u : 0u;
        mc->bond_count = 2u;
        mc->bonds[0] = (uint8_t)(i % 2);
        mc->bonds[1] = (uint8_t)(2 + ((i / 2) % 2));

        ShUnitDefEntry ue;
        memset(&ue, 0, sizeof(ue));
        ue.def_id = i + 1;
        snprintf(ue.id_str, sizeof(ue.id_str), "synth_t%d_%s_%d", tier, ranged ? "rng" : "mel", i);
        ue.base.max_hp = ranged ? (1300.0 + 260.0 * tier) : (2200.0 + 420.0 * tier);
        ue.base.atk = ranged ? (360.0 + 95.0 * tier) : (300.0 + 80.0 * tier);
        ue.base.def = ranged ? (90.0 + 20.0 * tier) : (250.0 + 60.0 * tier);
        ue.base.res = ranged ? 15.0 : 5.0;
        ue.base.aspd = 100.0;
        ue.base.bat = ranged ? 1.1 : 1.0;
        ue.base.block_cnt = ranged ? 1.0 : (tier >= 4 ? 3.0 : 2.0);
        ue.base.sp_recovery = 1.0;
        ue.base.cost = 10.0 + 2.0 * tier;
        ue.base.respawn_time = 15.0;

        ue.profile.dmg_type = ranged ? SH_DMG_ARTS : SH_DMG_PHYS;
        ue.profile.ranged = ranged;
        ue.profile.can_hit_fly = ranged;
        ue.profile.max_targets = 1;
        ue.profile.multi_hit = 1;
        ue.profile.dmg_mul = 1.0;
        ue.profile.splash_mul = 1.0;
        ue.profile.elem_id = -1;

        ue.skill.enabled = true;
        ue.skill.auto_cast = true;
        ue.skill.sp_type = 0;
        ue.skill.sp_cost = 10.0;
        ue.skill.init_sp = 5.0;
        ue.skill.duration = 5.0;
        ue.skill.atk_pct_bonus = 0.5;
        ue.skill.dmg_type_override = -1;

        if (ranged) {
            memcpy(ue.rel_range_rc, SH_SRV_RANGED_RANGE, sizeof(SH_SRV_RANGED_RANGE));
            ue.rel_range_count = 8;
        } else {
            memcpy(ue.rel_range_rc, SH_SRV_MELEE_RANGE, sizeof(SH_SRV_MELEE_RANGE));
            ue.rel_range_count = 2;
        }
        ue.tier = mc->tier;
        ue.pool_copies = mc->pool_copies;
        ue.bond_count = mc->bond_count;
        ue.bond_ids[0] = mc->bonds[0];
        ue.bond_ids[1] = mc->bonds[1];

        srv->chess_def_ids[i] = sh_gd_register_unit(srv->gd, &ue);
    }
    srv->has_chess_def_ids = true;

    srv->owned_default_grid = (ShGrid *)malloc(sizeof(ShGrid));
    if (!srv->owned_default_grid) return false;
    ShRect rect = { 0, SH_ROWS - 1, 0, SH_COLS - 1 };
    sh_grid_init(srv->owned_default_grid, rect);
    sh_grid_load_default_rows(srv->owned_default_grid, SH_SRV_SYNTH_STAGE_ROWS, SH_ROWS);
    sh_grid_prewarm(srv->owned_default_grid);
    srv->default_grid = srv->owned_default_grid;

    ShWaveTemplate *nw = srv_build_synth_wave(false);
    if (nw) srv->round_waves[srv->round_wave_count++] = nw;
    srv->boss_wave = srv_build_synth_wave(true);
    return true;
}

static void srv_destroy_game_data(ShServer *srv) {
    if (!srv) return;
    for (int32_t i = 0; i < srv->round_wave_count; i++) {
        if (srv->round_waves[i]) {
            sh_wave_template_destroy(srv->round_waves[i]);
            srv->round_waves[i] = NULL;
        }
    }
    srv->round_wave_count = 0;
    if (srv->boss_wave) {
        sh_wave_template_destroy(srv->boss_wave);
        srv->boss_wave = NULL;
    }
    if (srv->owned_default_grid) {
        sh_grid_free(srv->owned_default_grid);
        free(srv->owned_default_grid);
        srv->owned_default_grid = NULL;
    }
    srv->default_grid = NULL;
    if (srv->gd) {
        sh_gd_destroy(srv->gd);
        srv->gd = NULL;
    }
    if (srv->rules_catalog) {
        sh_match_rules_catalog_destroy(srv->rules_catalog);
        srv->rules_catalog = NULL;
    }
    if (srv->opkit_registry) {
        free(srv->opkit_registry);
        srv->opkit_registry = NULL;
    }
    free(srv->diy_kitted_json);
    srv->diy_kitted_json = NULL;
    srv->diy_kitted_len = 0u;
    if (srv->ds) {
        sh_data_destroy(srv->ds);
        srv->ds = NULL;
    }
}

static bool room_match_ensure(ShServer *srv, int32_t room_idx) {
    if (room_idx < 0) return false;
    uint32_t u = (uint32_t)room_idx;
    if (u < srv->room_match_cap) return true;
    uint32_t ncap = srv->room_match_cap ? srv->room_match_cap : 64u;
    while (ncap <= u) ncap *= 2u;
    ShRoomMatch *narr = (ShRoomMatch *)realloc(srv->room_matches, (size_t)ncap * sizeof(ShRoomMatch));
    if (!narr) return false;
    memset(narr + srv->room_match_cap, 0, (size_t)(ncap - srv->room_match_cap) * sizeof(ShRoomMatch));
    for (uint32_t ri = srv->room_match_cap; ri < ncap; ri++) {
        for (uint32_t si = 0u; si < SH_LOBBY_SPECTATORS_CAP; si++) {
            narr[ri].spec_watch_sessions[si] = -1;
        }
    }
    srv->room_matches = narr;
    srv->room_match_cap = ncap;
    return true;
}

static int32_t room_match_find_seat(const ShRoomMatch *rm, int32_t session_idx) {
    if (!rm || (!rm->lm && !rm->remote_match) || session_idx < 0) return -1;
    for (int32_t s = 0; s < rm->seat_count; s++) {
        if (rm->seat_sessions[s] == session_idx) return s;
    }
    return -1;
}

static const char *srv_role_str(ShServerRole r) {
    switch (r) {
        case SH_ROLE_STANDALONE:  return "standalone";
        case SH_ROLE_INGRESS:     return "ingress";
        case SH_ROLE_COORDINATOR: return "coordinator";
        case SH_ROLE_GAME_NODE:   return "game-node";
        default:                  return "standalone";
    }
}

static const char *srv_persist_backend_str(const ShServer *srv) {
    if (!srv || !srv->persister) return "none";
    switch (sh_persister_backend(srv->persister)) {
        case SH_PERSIST_BACKEND_REDIS: return "redis";
        case SH_PERSIST_BACKEND_DISK:  return "disk";
        default:                       return "none";
    }
}

static bool srv_init_keyring_ex(ShKeyring *ring, const char *file_path,
                                const char *secret_opt, const char *default_label,
                                bool *out_from_file) {
    if (out_from_file) *out_from_file = false;
    if (!ring || !default_label) return false;
    if (file_path && file_path[0] != '\0') {
        FILE *f = fopen(file_path, "rb");
        if (f) {
            char fbuf[4096];
            size_t n = fread(fbuf, 1u, sizeof(fbuf) - 1u, f);
            fclose(f);
            fbuf[n] = '\0';
            if (n > 0u && sh_keyring_parse(ring, fbuf, n)) {
                if (out_from_file) *out_from_file = true;
                return true;
            }
        }
    }
    if (secret_opt && secret_opt[0] != '\0') {
        size_t slen = strlen(secret_opt);
        if (sh_keyring_parse(ring, secret_opt, slen)) {
            if (out_from_file) *out_from_file = true;
            return true;
        }
        if (slen >= SH_SHA256_DIGEST_SIZE) {
            return sh_keyring_init(ring, default_label, (const uint8_t *)secret_opt, slen);
        }
        uint8_t derived[SH_SHA256_DIGEST_SIZE];
        sh_sha256((const uint8_t *)secret_opt, slen, derived);
        return sh_keyring_init(ring, default_label, derived, sizeof(derived));
    }
    uint8_t rnd[SH_SHA256_DIGEST_SIZE];
    if (!sh_random_bytes(rnd, sizeof(rnd))) return false;
    if (!sh_keyring_init(ring, default_label, rnd, sizeof(rnd))) return false;
    ring->ephemeral = true;
    return true;
}

static void owner_name_normalize(const char *in, char *out, size_t cap) {
    if (!out || cap == 0u) return;
    out[0] = '\0';
    if (!in) return;
    size_t j = 0u;
    const unsigned char *p = (const unsigned char *)in;
    while (*p && j + 3u < cap) {
        unsigned char b = *p;
        /* Skip ASCII whitespace */
        if (b <= 0x20u) { p++; continue; }
        /* ASCII uppercase -> lowercase */
        if (b >= 'A' && b <= 'Z') { out[j++] = (char)(b + 32u); p++; continue; }
        if (b < 0x80u) { out[j++] = (char)b; p++; continue; }
        /* UTF-8 ß (C3 9F) -> ss */
        if (b == 0xC3u && p[1] == 0x9Fu) {
            out[j++] = 's'; out[j++] = 's'; p += 2; continue;
        }
        /* UTF-8 zero-width spaces: E2 80 8B..8D, E2 80 AF, EF BB BF */
        if ((b == 0xE2u && p[1] == 0x80u && (p[2] == 0x8Bu || p[2] == 0x8Cu || p[2] == 0x8Du || p[2] == 0xAFu)) ||
            (b == 0xEFu && p[1] == 0xBBu && p[2] == 0xBFu) ||
            (b == 0xE3u && p[1] == 0x80u && p[2] == 0x80u)) {
            p += 3; continue;
        }
        /* Fullwidth ASCII FF01..FF5E: EF BC 81..BF -> 21..5F, EF BD 80..9E -> 60..7E */
        if (b == 0xEFu && p[1] == 0xBCu && p[2] >= 0x81u && p[2] <= 0xBFu) {
            unsigned char ch = (unsigned char)(p[2] - 0x60u);
            if (ch >= 'A' && ch <= 'Z') ch = (unsigned char)(ch + 32u);
            out[j++] = (char)ch; p += 3; continue;
        }
        if (b == 0xEFu && p[1] == 0xBDu && p[2] >= 0x80u && p[2] <= 0x9Eu) {
            unsigned char ch = (unsigned char)(p[2] - 0x20u);
            if (ch >= 'A' && ch <= 'Z') ch = (unsigned char)(ch + 32u);
            out[j++] = (char)ch; p += 3; continue;
        }
        out[j++] = (char)b;
        p++;
    }
    out[j] = '\0';
}

static void srv_load_owner_file(ShServer *srv, const char *path) {
    srv->has_owner_file = false;
    srv->owner_key_sha256[0] = '\0';
    srv->owner_reserved_count = 0u;
    if (!path || !path[0]) return;
    FILE *f = fopen(path, "rb");
    if (!f) return;
    uint8_t buf[8192];
    size_t n = fread(buf, 1u, sizeof(buf) - 1u, f);
    fclose(f);
    if (n < 2u) return;
    buf[n] = '\0';
    char hash[80] = "";
    if (!js_get_string(buf, n, "keySha256", hash, sizeof(hash)) || strlen(hash) != 64u) return;
    for (size_t i = 0u; i < 64u; i++) {
        char ch = hash[i];
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F'))) return;
        srv->owner_key_sha256[i] = (char)tolower((unsigned char)ch);
    }
    srv->owner_key_sha256[64] = '\0';
    const uint8_t *nv = NULL; size_t nl = 0u;
    if (js_find_field(buf, n, "names", &nv, &nl) && nl >= 2u && nv[0] == '[') {
        size_t p = js_skip_ws(nv, nl, 1u);
        while (p < nl && nv[p] != ']' && srv->owner_reserved_count < 32u) {
            size_t ve = js_skip_value(nv, nl, p);
            if (ve == SIZE_MAX) break;
            char raw_n[64] = "", norm_n[64] = "";
            if (nv[p] == '"' && js_unescape_string(nv + p, ve - p, raw_n, sizeof(raw_n))) {
                owner_name_normalize(raw_n, norm_n, sizeof(norm_n));
                if (norm_n[0]) {
                    snprintf(srv->owner_reserved[srv->owner_reserved_count++], 64u, "%s", norm_n);
                }
            }
            p = js_skip_ws(nv, nl, ve);
            if (p < nl && nv[p] == ',') p = js_skip_ws(nv, nl, p + 1u);
        }
    }
    srv->has_owner_file = true;
}

static bool srv_owner_verify(const ShServer *srv, const char *key) {
    if (!srv || !srv->has_owner_file || !key || !key[0]) return false;
    uint8_t digest[SH_SHA256_DIGEST_SIZE];
    sh_sha256((const uint8_t *)key, strlen(key), digest);
    static const char hx[] = "0123456789abcdef";
    char got[65];
    for (size_t i = 0u; i < SH_SHA256_DIGEST_SIZE; i++) {
        got[i * 2u] = hx[(digest[i] >> 4) & 0x0Fu];
        got[i * 2u + 1u] = hx[digest[i] & 0x0Fu];
    }
    got[64] = '\0';
    unsigned diff = 0u;
    for (size_t i = 0u; i < 64u; i++) diff |= (unsigned)(got[i] ^ srv->owner_key_sha256[i]);
    return diff == 0u;
}

static bool srv_owner_is_reserved(const ShServer *srv, const char *name) {
    if (!srv || !srv->has_owner_file || !name || !name[0]) return false;
    char norm[64];
    owner_name_normalize(name, norm, sizeof(norm));
    if (!norm[0]) return false;
    for (uint32_t i = 0u; i < srv->owner_reserved_count; i++) {
        if (strcmp(srv->owner_reserved[i], norm) == 0) return true;
    }
    return false;
}

static void srv_sync_maintenance(ShServer *srv, int64_t now_ms, bool force) {
    if (!srv || !srv->has_online_limit) return;
    (void)sh_online_limit_poll(&srv->online_limit, now_ms, force);
    bool cur = srv->online_limit.values.maintenance;
    ShLobbyCaps caps = srv->cfg.has_lobby_caps ? srv->cfg.lobby_caps : (ShLobbyCaps){0};
    caps.online_limit = (srv->online_limit.values.limit > 0) ? (uint32_t)srv->online_limit.values.limit : caps.online_limit;
    caps.maintenance = cur ? 1u : 0u;
    sh_lobby_set_caps(srv->lobby, &caps);
    if (cur != srv->last_maintenance) {
        srv->last_maintenance = cur;
        srv->maint_presence_seq++;
        uint64_t seq = sh_lobby_presence_seq(srv->lobby) + srv->maint_presence_seq;
        char pbuf[256];
        int32_t plen = sh_lobby_emit_presence_json(srv->lobby, seq, now_ms, pbuf, sizeof(pbuf));
        if (plen > 0) {
            for (uint32_t ci = 0u; ci < srv->max_conns; ci++) {
                ShConn *cn = &srv->conns[ci];
                if (cn->active && cn->state == SH_CONN_WS && cn->session_idx >= 0) {
                    (void)conn_send_ws_frame(srv, (int32_t)ci, SH_WS_OP_TEXT,
                                             (const uint8_t *)pbuf, (size_t)plen, false);
                }
            }
        }
    }
}

static void srv_persist_match_checkpoint(ShServer *srv, ShRoomMatch *rm) {
    if (!srv || !srv->persister || !rm || !rm->lm) return;
    ShLiveMatch *lm = rm->lm;
    if (lm->phase != SH_PHASE_ROUND_START && lm->phase != SH_PHASE_PREP) return;
    if (lm->phase == rm->last_cp_phase && lm->round == rm->last_cp_round) return;

    size_t need = sh_live_match_checkpoint_size(lm);
    if (need == 0u || !srv_ensure_u8_buf(&srv->cp_buf, &srv->cp_cap, need)) return;
    size_t out_len = 0u;
    if (sh_live_match_checkpoint_save(lm, srv->cp_buf, srv->cp_cap, &out_len) != SH_LIVE_OK) {
        return;
    }
    char cp_id[48];
    snprintf(cp_id, sizeof(cp_id), "m%u", lm->cfg.match_id);
    if (sh_persister_save_checkpoint(srv->persister, cp_id, srv->cp_buf, out_len) == SH_PERSIST_OK) {
        rm->last_cp_phase = lm->phase;
        rm->last_cp_round = lm->round;
    }
}

static void srv_emit_match_receipts(ShServer *srv, ShRoomMatch *rm, int64_t now_ms) {
    if (!srv || !rm || !rm->lm || rm->receipt_emitted || srv->rc_ring.count == 0u) return;
    rm->receipt_emitted = true;

    const ShLiveMatch *lm = rm->lm;
    bool has_ai = false;
    for (int32_t s = 0; s < rm->seat_count; s++) {
        if (rm->seat_sessions[s] < 0) {
            has_ai = true;
            break;
        }
    }

    const ShRoom *room = sh_lobby_get_room(srv->lobby, rm->room_idx);
    const char *mode_str = (room && room->mode == SH_ROOM_SOLO)
                               ? "solo"
                               : ((lm->match.num_players <= 1) ? "solo" : "coop");
    const char *diff_str = "NORMAL";
    if (strcmp(lm->difficulty, "FUNNY") == 0 || strcmp(lm->difficulty, "NORMAL") == 0 ||
        strcmp(lm->difficulty, "HARD") == 0 || strcmp(lm->difficulty, "ABYSS") == 0) {
        diff_str = lm->difficulty;
    } else if (room) {
        diff_str = diff_to_str(room->difficulty);
    }

    int32_t rp_val = lm->rounds_passed;
    if (rp_val < 0) rp_val = 0;
    if (rp_val > (int32_t)SH_RECEIPT_MAX_ROUNDS) rp_val = (int32_t)SH_RECEIPT_MAX_ROUNDS;

    for (int32_t s = 0; s < rm->seat_count; s++) {
        int32_t sidx = rm->seat_sessions[s];
        if (sidx < 0 || (uint32_t)sidx >= srv->session_map_cap) continue;
        int32_t cidx = srv->session_to_conn[sidx];
        if (cidx < 0 || !srv->conns[cidx].active || srv->conns[cidx].state != SH_CONN_WS) continue;
        ShConn *c = &srv->conns[cidx];

        ShReceipt rc;
        memset(&rc, 0, sizeof(rc));
        if (c->has_identity && strlen(c->identity_sub) == 22u) {
            memcpy(rc.sub, c->identity_sub, 23u);
        } else {
            char sub_in[128];
            int sn = snprintf(sub_in, sizeof(sub_in), "sub|%s",
                              lm->player_ids[s][0] ? lm->player_ids[s] : "anon");
            if (sn <= 0) continue;
            uint8_t mac[SH_SHA256_DIGEST_SIZE];
            sh_hmac_sha256(srv->rc_ring.gens[0].key, srv->rc_ring.gens[0].key_len,
                           (const uint8_t *)sub_in, (size_t)sn, mac);
            if (sh_b64url_encode(mac, 16u, rc.sub, sizeof(rc.sub)) != 22u) continue;
        }
        snprintf(rc.mode, sizeof(rc.mode), "%.7s", mode_str);
        snprintf(rc.diff, sizeof(rc.diff), "%.15s", diff_str);
        snprintf(rc.ver, sizeof(rc.ver), "%s", "strongholdc1");
        rc.w = lm->victory ? 1u : 0u;
        rc.rp = (uint8_t)rp_val;
        int32_t tr_val = lm->seats[s].perfect_rounds;
        if (tr_val < 0) tr_val = 0;
        if (tr_val > (int32_t)SH_RECEIPT_MAX_TROPHIES) tr_val = (int32_t)SH_RECEIPT_MAX_TROPHIES;
        rc.tr = (uint8_t)tr_val;
        rc.ai = has_ai ? 1u : 0u;
        rc.mod = (room && room->modded) ? 1u : 0u;
        rc.elo = (room && (room->exp_flags & SH_EXP_ELO)) ? 1u : 0u;

        char rc_tok[SH_RECEIPT_MAX_LEN + 1u];
        size_t rlen = sh_receipt_issue(&srv->rc_ring, &rc, now_ms, rc_tok, sizeof(rc_tok));
        if (rlen == 0u) continue;
        srv->rc_issued_cnt++;

        char msg[SH_RECEIPT_MAX_LEN + 64u];
        int mn = snprintf(msg, sizeof(msg), "{\"t\":\"m.receipt\",\"rc\":\"%s\"}", rc_tok);
        if (mn > 0 && (size_t)mn < sizeof(msg)) {
            (void)sh_server_send_text(srv, c->conn_id, msg, (size_t)mn, false);
        }
    }
}

static int32_t rm_spec_get_watch_seat(const ShRoomMatch *rm, int32_t sidx) {
    if (!rm || !rm->lm) return 0;
    int32_t pref = -1;
    if (sidx >= 0) {
        for (uint32_t i = 0u; i < SH_LOBBY_SPECTATORS_CAP; i++) {
            if (rm->spec_watch_sessions[i] == sidx) {
                pref = rm->spec_watch_seats[i];
                break;
            }
        }
    }
    int32_t resolved = sh_live_match_resolve_follow_seat(rm->lm, pref, -1);
    return resolved >= 0 ? resolved : 0;
}

static bool json_tmp_ensure(ShServer *srv, size_t need);

static void srv_send_watch_snapshot(ShServer *srv, uint32_t conn_id, const ShLiveMatch *lm,
                                    int32_t ws, bool is_unite, bool send_prep_scout) {
    if (!srv || !lm || ws < 0 || ws >= lm->match.num_players) return;
    if (sh_phase_is_combat(lm->phase)) {
        size_t flen = sh_live_match_emit_field_json(lm, ws, srv->json_tmp, srv->json_tmp_cap);
        if (flen >= srv->json_tmp_cap && json_tmp_ensure(srv, flen + 1u)) {
            flen = sh_live_match_emit_field_json(lm, ws, srv->json_tmp, srv->json_tmp_cap);
        }
        if (flen > 0u && flen < srv->json_tmp_cap) {
            (void)sh_server_send_text(srv, conn_id, srv->json_tmp, flen, false);
        }
        size_t slen = sh_live_match_emit_snap_for_seat(lm, ws, is_unite, srv->json_tmp, srv->json_tmp_cap);
        if (slen >= srv->json_tmp_cap && json_tmp_ensure(srv, slen + 1u)) {
            slen = sh_live_match_emit_snap_for_seat(lm, ws, is_unite, srv->json_tmp, srv->json_tmp_cap);
        }
        if (slen > 0u && slen < srv->json_tmp_cap) {
            (void)sh_server_send_text(srv, conn_id, srv->json_tmp, slen, false);
        }
        size_t dlen = sh_live_match_emit_damage_snapshot(lm, srv->json_tmp, srv->json_tmp_cap);
        if (dlen >= srv->json_tmp_cap && json_tmp_ensure(srv, dlen + 1u)) {
            dlen = sh_live_match_emit_damage_snapshot(lm, srv->json_tmp, srv->json_tmp_cap);
        }
        if (dlen > 0u && dlen < srv->json_tmp_cap) {
            (void)sh_server_send_text(srv, conn_id, srv->json_tmp, dlen, false);
        }
    } else if (send_prep_scout &&
               (lm->phase == SH_PHASE_PREP || lm->phase == SH_PHASE_SP_DRAFT || lm->phase == SH_PHASE_ROUND_START)) {
        size_t flen = sh_live_match_emit_prep_field_json(lm, ws, srv->json_tmp, srv->json_tmp_cap);
        if (flen >= srv->json_tmp_cap && json_tmp_ensure(srv, flen + 1u)) {
            flen = sh_live_match_emit_prep_field_json(lm, ws, srv->json_tmp, srv->json_tmp_cap);
        }
        if (flen > 0u && flen < srv->json_tmp_cap) {
            (void)sh_server_send_text(srv, conn_id, srv->json_tmp, flen, false);
        }
        size_t dlen = sh_live_match_emit_damage_snapshot(lm, srv->json_tmp, srv->json_tmp_cap);
        if (dlen >= srv->json_tmp_cap && json_tmp_ensure(srv, dlen + 1u)) {
            dlen = sh_live_match_emit_damage_snapshot(lm, srv->json_tmp, srv->json_tmp_cap);
        }
        if (dlen > 0u && dlen < srv->json_tmp_cap) {
            (void)sh_server_send_text(srv, conn_id, srv->json_tmp, dlen, false);
        }
    }
}

static void rm_spec_set_watch_seat(ShRoomMatch *rm, int32_t sidx, int32_t seat) {
    if (!rm || sidx < 0) return;
    int32_t free_i = -1;
    for (uint32_t i = 0u; i < SH_LOBBY_SPECTATORS_CAP; i++) {
        if (rm->spec_watch_sessions[i] == sidx) {
            rm->spec_watch_seats[i] = seat;
            return;
        }
        if (free_i < 0 && rm->spec_watch_sessions[i] < 0) free_i = (int32_t)i;
    }
    if (free_i >= 0) {
        rm->spec_watch_sessions[free_i] = sidx;
        rm->spec_watch_seats[free_i] = seat;
    }
}

static void room_match_dispose_ex(ShServer *srv, int32_t room_idx, int32_t skip_unbind_cidx) {
    if (!srv || room_idx < 0 || (uint32_t)room_idx >= srv->room_match_cap) return;
    ShRoomMatch *rm = &srv->room_matches[room_idx];
    if (rm->remote_match) {
        uint32_t ended_mid = rm->remote_match_id;
        if (rm->remote_node_idx >= 0 && (uint32_t)rm->remote_node_idx < srv->game_node_count) {
            if (srv->game_nodes[rm->remote_node_idx].active_matches > 0u) {
                srv->game_nodes[rm->remote_node_idx].active_matches--;
            }
        }
        if (srv->remote_matches > 0u) srv->remote_matches--;
        if (srv->active_matches > 0u) srv->active_matches--;
        for (int32_t ms = 0; ms < rm->seat_count && ms < SH_MAX_PLAYER_CAPACITY; ms++) {
            int32_t ss = rm->seat_sessions[ms];
            if (ss >= 0 && (uint32_t)ss < srv->session_map_cap) {
                int32_t cidx = srv->session_to_conn[ss];
                if (cidx >= 0 && cidx != skip_unbind_cidx && srv->conns[cidx].active) {
                    srv_coord_send_unbind_to_conn(srv, cidx, ended_mid);
                }
            }
        }
        const ShRoom *dr = sh_lobby_get_room(srv->lobby, room_idx);
        if (dr) {
            uint32_t spc = 0u;
            const ShSpectator *sps = sh_lobby_room_spectators(dr, &spc);
            for (uint32_t i = 0u; i < spc; i++) {
                int32_t ss = sps[i].session_idx;
                if (ss >= 0 && (uint32_t)ss < srv->session_map_cap) {
                    int32_t cidx = srv->session_to_conn[ss];
                    if (cidx >= 0 && cidx != skip_unbind_cidx && srv->conns[cidx].active) {
                        srv_coord_send_unbind_to_conn(srv, cidx, ended_mid);
                    }
                }
            }
        }
        memset(rm, 0, sizeof(*rm));
    }
    if (rm->lm) {
        sh_live_match_destroy(rm->lm);
        rm->lm = NULL;
        if (srv->active_matches > 0u) srv->active_matches--;
    }
    rm->seat_count = 0;
    rm->prepared = false;
    rm->cluster_bound = false;
    rm->receipt_emitted = false;
    rm->spec_ticket_valid = false;
    for (uint32_t i = 0u; i < SH_LOBBY_SPECTATORS_CAP; i++) {
        rm->spec_watch_sessions[i] = -1;
        rm->spec_watch_seats[i] = 0;
    }
    rm->last_cp_phase = SH_PHASE_ENDED;
    rm->last_cp_round = -1;
}

static void room_match_dispose(ShServer *srv, int32_t room_idx) {
    room_match_dispose_ex(srv, room_idx, -1);
}

static void room_match_finish(ShServer *srv, int32_t room_idx, int64_t now_ms) {
    char notify_code[8] = "";
    uint32_t notify_mid = 0u;
    bool need_gn_notify = false;
    if (srv && room_idx >= 0 && (uint32_t)room_idx < srv->room_match_cap) {
        ShRoomMatch *rm = &srv->room_matches[room_idx];
        if (rm->lm) {
            if (srv->cfg.role == SH_ROLE_GAME_NODE && rm->prepared) {
                const ShRoom *rgn = sh_lobby_get_room(srv->lobby, room_idx);
                if (rgn) snprintf(notify_code, sizeof(notify_code), "%s", rgn->code);
                notify_mid = rm->lm->cfg.match_id;
                need_gn_notify = true;
            }
            /* Capture post-match result replay for connected/non-left human seats */
            const ShRoom *r0 = sh_lobby_get_room(srv->lobby, room_idx);
            uint32_t hmask = 0u;
            if (r0) {
                for (uint8_t si = 0u; si < r0->capacity && si < SH_LOBBY_MAX_SEATS; si++) {
                    if (r0->seats[si].occupied && !r0->seats[si].is_bot && !r0->seats[si].left) {
                        hmask |= (UINT32_C(1) << si);
                    }
                }
            }
            if (hmask != 0u) {
                size_t pcap = 65536u, rcap = 65536u;
                char *pbuf = (char *)malloc(pcap);
                char *rbuf = (char *)malloc(rcap);
                if (pbuf && rbuf) {
                    size_t pl = sh_live_match_emit_public_json(rm->lm, now_ms, pbuf, pcap);
                    if (pl >= pcap && pl < 524288u) {
                        pcap = pl + 64u;
                        char *np = (char *)realloc(pbuf, pcap);
                        if (np) { pbuf = np; pl = sh_live_match_emit_public_json(rm->lm, now_ms, pbuf, pcap); }
                    }
                    size_t rl = sh_live_match_emit_result_json(rm->lm, rbuf, rcap);
                    if (rl >= rcap && rl < 524288u) {
                        rcap = rl + 64u;
                        char *nr = (char *)realloc(rbuf, rcap);
                        if (nr) { rbuf = nr; rl = sh_live_match_emit_result_json(rm->lm, rbuf, rcap); }
                    }
                    if (pl > 0u && pl < pcap && rl > 0u && rl < rcap) {
                        sh_lobby_set_result_replay(srv->lobby, room_idx, pbuf, rbuf, hmask);
                    }
                }
                free(pbuf);
                free(rbuf);
            }
            if (srv->persister) {
                char cp_id[48];
                snprintf(cp_id, sizeof(cp_id), "m%u", rm->lm->cfg.match_id);
                (void)sh_persister_del_checkpoint(srv->persister, cp_id);
                (void)sh_persister_save_lobby_head(
                    srv->persister,
                    (srv->cfg.role == SH_ROLE_STANDALONE) ? "local" : "cluster",
                    now_ms);
            }
        }
    }
    int32_t gn_cleanup_sessions[SH_LOBBY_MAX_SEATS + SH_LOBBY_SPECTATORS_CAP];
    int32_t gn_cleanup_cnt = 0;
    if (need_gn_notify) {
        const ShRoom *rgn = sh_lobby_get_room(srv->lobby, room_idx);
        if (rgn) {
            for (uint8_t si = 0u; si < rgn->capacity && si < SH_LOBBY_MAX_SEATS; si++) {
                if (rgn->seats[si].occupied && !rgn->seats[si].is_bot && rgn->seats[si].session_idx >= 0) {
                    gn_cleanup_sessions[gn_cleanup_cnt++] = rgn->seats[si].session_idx;
                }
            }
            uint32_t spc = 0u;
            const ShSpectator *sps = sh_lobby_room_spectators(rgn, &spc);
            for (uint32_t i = 0u; i < spc && gn_cleanup_cnt < (int32_t)(SH_LOBBY_MAX_SEATS + SH_LOBBY_SPECTATORS_CAP); i++) {
                if (sps[i].session_idx >= 0) gn_cleanup_sessions[gn_cleanup_cnt++] = sps[i].session_idx;
            }
        }
    }
    room_match_dispose(srv, room_idx);
    (void)sh_lobby_end_match(srv->lobby, room_idx, now_ms);
    broadcast_room_state(srv, room_idx, now_ms);
    if (need_gn_notify) {
        srv_gamenode_notify_ended(srv, notify_code, notify_mid);
        /* Release temporary synthetic sessions & detach/unbind game sockets so slots never leak */
        for (int32_t ci = 0; ci < gn_cleanup_cnt; ci++) {
            int32_t cs = gn_cleanup_sessions[ci];
            if (cs >= 0 && (uint32_t)cs < srv->session_map_cap) {
                int32_t cidx = srv->session_to_conn[cs];
                if (cidx >= 0 && (uint32_t)cidx < srv->max_conns && srv->conns[cidx].active) {
                    static const char unbind_msg[] = "{\"t\":\"_cluster.unbind\"}";
                    (void)conn_send_ws_frame(srv, cidx, SH_WS_OP_TEXT,
                                             (const uint8_t *)unbind_msg, sizeof(unbind_msg) - 1u, false);
                    srv->conns[cidx].session_idx = -1;
                    srv->conns[cidx].session_id = 0u;
                    srv->conns[cidx].close_after_tx = true;
                }
                srv->session_to_conn[cs] = -1;
            }
            sh_lobby_unregister_session(srv->lobby, cs, now_ms);
        }
    }
}

static void srv_send_result_replay(ShServer *srv, int32_t idx, int32_t room_idx, const ShSession *s) {
    if (!srv || !s || s->is_spectator || s->seat_idx < 0 || s->seat_idx >= SH_LOBBY_MAX_SEATS) return;
    const ShRoom *r = sh_lobby_get_room(srv->lobby, room_idx);
    if (!r || r->in_match) return;
    if ((r->result_replay_mask & (UINT32_C(1) << (uint32_t)s->seat_idx)) == 0u) return;
    if (r->last_result_pub_json && r->last_result_pub_json[0]) {
        (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT,
                                 (const uint8_t *)r->last_result_pub_json,
                                 strlen(r->last_result_pub_json), false);
    }
    if (r->last_result_json && r->last_result_json[0]) {
        (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT,
                                 (const uint8_t *)r->last_result_json,
                                 strlen(r->last_result_json), false);
    }
    char lbuf[1024];
    int32_t ln = sh_lobby_emit_likes_mine_json(srv->lobby, room_idx, s->player_id, lbuf, sizeof(lbuf));
    if (ln > 0) {
        (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)lbuf, (size_t)ln, false);
    }
}

static bool json_tmp_ensure(ShServer *srv, size_t need) {
    if (srv->json_tmp_cap >= need) return true;
    size_t ncap = srv->json_tmp_cap ? srv->json_tmp_cap : SH_SRV_JSON_TMP_CAP;
    while (ncap < need) {
        if (ncap > (SIZE_MAX / 2u)) return false;
        ncap *= 2u;
    }
    char *nb = (char *)realloc(srv->json_tmp, ncap);
    if (!nb) return false;
    srv->json_tmp = nb;
    srv->json_tmp_cap = ncap;
    return true;
}

static void match_emit_cb_impl(
    ShServer *srv, ShRoomMatch *rm, int32_t target_seat_or_all,
    const char *msg_type, const char *json_ptr, size_t json_len)
{
    if (!srv || !rm || !rm->lm || !json_ptr || json_len == 0u) return;
    /* Server-authoritative combat streams m.field + b.snap + b.ev + b.damage directly */
    if (msg_type && strcmp(msg_type, "b.start") == 0) return;

    bool droppable = (msg_type && strcmp(msg_type, "b.snap") == 0);
    bool is_private = (msg_type && (strcmp(msg_type, "m.private") == 0 ||
                                    strcmp(msg_type, "m.peek") == 0 ||
                                    strcmp(msg_type, "m.unitStats") == 0 ||
                                    strcmp(msg_type, "m.toast") == 0 ||
                                    strcmp(msg_type, "m.layer") == 0 ||
                                    strcmp(msg_type, "m.removed") == 0 ||
                                    strcmp(msg_type, "m.result") == 0));

    /* Per-recipient m.result with top-level playerId (matches Node settle.js:187) */
    if (msg_type && strcmp(msg_type, "m.result") == 0 && target_seat_or_all == SH_EMIT_ALL) {
        for (int32_t s = 0; s < rm->seat_count && s < rm->lm->match.num_players; s++) {
            int32_t sidx = rm->seat_sessions[s];
            if (sidx < 0 || (uint32_t)sidx >= srv->session_map_cap) continue;
            int32_t cidx = srv->session_to_conn[sidx];
            if (cidx < 0 || !srv->conns[cidx].active || srv->conns[cidx].state != SH_CONN_WS) continue;
            size_t rlen = sh_live_match_emit_result_json_for_seat(
                rm->lm, s, rm->lm->player_ids[s], srv->json_tmp, srv->json_tmp_cap);
            if (rlen >= srv->json_tmp_cap && json_tmp_ensure(srv, rlen + 1u)) {
                rlen = sh_live_match_emit_result_json_for_seat(
                    rm->lm, s, rm->lm->player_ids[s], srv->json_tmp, srv->json_tmp_cap);
            }
            if (rlen > 0u && rlen < srv->json_tmp_cap) {
                (void)sh_server_send_text(srv, srv->conns[cidx].conn_id, srv->json_tmp, rlen, false);
            }
        }
        const ShRoom *r = sh_lobby_get_room(srv->lobby, rm->room_idx);
        if (r) {
            uint32_t spec_cnt = 0u;
            const ShSpectator *specs = sh_lobby_room_spectators(r, &spec_cnt);
            for (uint32_t i = 0u; i < spec_cnt; i++) {
                int32_t sidx = specs[i].session_idx;
                if (sidx < 0 || (uint32_t)sidx >= srv->session_map_cap) continue;
                int32_t cidx = srv->session_to_conn[sidx];
                if (cidx < 0 || !srv->conns[cidx].active || srv->conns[cidx].state != SH_CONN_WS) continue;
                const ShSession *ss = sh_lobby_get_session(srv->lobby, sidx);
                size_t rlen = sh_live_match_emit_result_json_for_seat(
                    rm->lm, -1, ss ? ss->player_id : NULL, srv->json_tmp, srv->json_tmp_cap);
                if (rlen >= srv->json_tmp_cap && json_tmp_ensure(srv, rlen + 1u)) {
                    rlen = sh_live_match_emit_result_json_for_seat(
                        rm->lm, -1, ss ? ss->player_id : NULL, srv->json_tmp, srv->json_tmp_cap);
                }
                if (rlen > 0u && rlen < srv->json_tmp_cap) {
                    (void)sh_server_send_text(srv, srv->conns[cidx].conn_id, srv->json_tmp, rlen, false);
                }
            }
        }
        srv_emit_match_receipts(srv, rm, srv_now_ms());
        return;
    }

    uint32_t targets[SH_LOBBY_MAX_SEATS + 64u];
    uint32_t tcount = 0u;
    const uint32_t tmax = (uint32_t)(sizeof(targets) / sizeof(targets[0]));

    if (target_seat_or_all == SH_EMIT_ALL) {
        for (int32_t s = 0; s < rm->seat_count && tcount < tmax; s++) {
            int32_t sidx = rm->seat_sessions[s];
            if (sidx < 0 || (uint32_t)sidx >= srv->session_map_cap) continue;
            int32_t cidx = srv->session_to_conn[sidx];
            if (cidx >= 0 && srv->conns[cidx].active && srv->conns[cidx].state == SH_CONN_WS) {
                targets[tcount++] = srv->conns[cidx].conn_id;
            }
        }
        const ShRoom *r = sh_lobby_get_room(srv->lobby, rm->room_idx);
        if (r) {
            uint32_t spec_cnt = 0u;
            const ShSpectator *specs = sh_lobby_room_spectators(r, &spec_cnt);
            for (uint32_t i = 0; i < spec_cnt && tcount < tmax; i++) {
                int32_t sidx = specs[i].session_idx;
                if (sidx >= 0 && (uint32_t)sidx < srv->session_map_cap) {
                    int32_t cidx = srv->session_to_conn[sidx];
                    if (cidx >= 0 && srv->conns[cidx].active && srv->conns[cidx].state == SH_CONN_WS) {
                        targets[tcount++] = srv->conns[cidx].conn_id;
                    }
                }
            }
        }
    } else if (target_seat_or_all >= 0 && target_seat_or_all < rm->seat_count) {
        if (is_private) {
            int32_t sidx = rm->seat_sessions[target_seat_or_all];
            if (sidx >= 0 && (uint32_t)sidx < srv->session_map_cap) {
                int32_t cidx = srv->session_to_conn[sidx];
                if (cidx >= 0 && srv->conns[cidx].active && srv->conns[cidx].state == SH_CONN_WS) {
                    targets[tcount++] = srv->conns[cidx].conn_id;
                }
            }
        } else {
            /* Battle frames (b.snap, b.sync, b.damage, b.ev, m.field) & prep-scout frames (m.field.prep):
             * deliver to watching seats + spectators (skip own seat for m.field.prep since owner uses m.private) */
            bool is_prep_scout = (msg_type && strcmp(msg_type, "m.field.prep") == 0);
            for (int32_t hs = 0; hs < rm->seat_count && tcount < tmax; hs++) {
                if (is_prep_scout && hs == target_seat_or_all) continue;
                if (rm->lm->seats[hs].watch_seat != target_seat_or_all) continue;
                int32_t sidx = rm->seat_sessions[hs];
                if (sidx < 0 || (uint32_t)sidx >= srv->session_map_cap) continue;
                int32_t cidx = srv->session_to_conn[sidx];
                if (cidx >= 0 && srv->conns[cidx].active && srv->conns[cidx].state == SH_CONN_WS) {
                    targets[tcount++] = srv->conns[cidx].conn_id;
                }
            }
            {
                const ShRoom *r = sh_lobby_get_room(srv->lobby, rm->room_idx);
                if (r) {
                    uint32_t spec_cnt = 0u;
                    const ShSpectator *specs = sh_lobby_room_spectators(r, &spec_cnt);
                    for (uint32_t i = 0; i < spec_cnt && tcount < tmax; i++) {
                        int32_t sidx = specs[i].session_idx;
                        if (rm_spec_get_watch_seat(rm, sidx) != target_seat_or_all) continue;
                        if (sidx >= 0 && (uint32_t)sidx < srv->session_map_cap) {
                            int32_t cidx = srv->session_to_conn[sidx];
                            if (cidx >= 0 && srv->conns[cidx].active && srv->conns[cidx].state == SH_CONN_WS) {
                                targets[tcount++] = srv->conns[cidx].conn_id;
                            }
                        }
                    }
                }
            }
        }
    }

    if (tcount == 1u) {
        (void)sh_server_send_text(srv, targets[0], json_ptr, json_len, droppable);
    } else if (tcount > 1u) {
        (void)sh_server_broadcast_text(srv, targets, tcount, json_ptr, json_len, droppable);
    }

    if (msg_type && strcmp(msg_type, "m.result") == 0) {
        srv_emit_match_receipts(srv, rm, srv_now_ms());
    }
}

typedef struct ShMatchEmitCtx {
    ShServer    *srv;
    ShRoomMatch *rm;
} ShMatchEmitCtx;

static void match_emit_cb(
    void *ctx, int32_t target_seat_or_all, const char *msg_type,
    const char *json_ptr, size_t json_len)
{
    ShMatchEmitCtx *ec = (ShMatchEmitCtx *)ctx;
    match_emit_cb_impl(ec->srv, ec->rm, target_seat_or_all, msg_type, json_ptr, json_len);
}

static void flush_match_dirty(ShServer *srv, ShRoomMatch *rm, int64_t now_ms) {
    if (!srv || !rm || !rm->lm) return;
    ShLiveMatch *lm = rm->lm;

    bool was_dirty_public = lm->dirty_public;
    if (lm->dirty_public) {
        size_t len = sh_live_match_emit_public_json(lm, now_ms, srv->json_tmp, srv->json_tmp_cap);
        if (len >= srv->json_tmp_cap && json_tmp_ensure(srv, len + 1u)) {
            len = sh_live_match_emit_public_json(lm, now_ms, srv->json_tmp, srv->json_tmp_cap);
        }
        if (len > 0u && len < srv->json_tmp_cap) {
            match_emit_cb_impl(srv, rm, SH_EMIT_ALL, "m.public", srv->json_tmp, len);
        }
        lm->dirty_public = false;
    }

    uint32_t orig_priv_mask = lm->dirty_private_mask;
    if (lm->dirty_private_mask != 0u) {
        uint32_t mask = lm->dirty_private_mask;
        lm->dirty_private_mask = 0u;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            if (!(mask & (UINT32_C(1) << (uint32_t)s))) continue;
            if (rm->seat_sessions[s] < 0) continue; /* skip bots */
            size_t len = sh_live_match_emit_private_json(lm, s, srv->json_tmp, srv->json_tmp_cap);
            if (len >= srv->json_tmp_cap && json_tmp_ensure(srv, len + 1u)) {
                len = sh_live_match_emit_private_json(lm, s, srv->json_tmp, srv->json_tmp_cap);
            }
            if (len > 0u && len < srv->json_tmp_cap) {
                match_emit_cb_impl(srv, rm, s, "m.private", srv->json_tmp, len);
            }
        }
    }

    /* Prep-scouting live m.field pushes for spectators & teammates watching another seat */
    if (lm->phase == SH_PHASE_PREP && (was_dirty_public || orig_priv_mask != 0u)) {
        const ShRoom *pr = sh_lobby_get_room(srv->lobby, rm->room_idx);
        uint32_t sp_cnt = 0u;
        const ShSpectator *sps = pr ? sh_lobby_room_spectators(pr, &sp_cnt) : NULL;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            bool seat_changed = was_dirty_public || ((orig_priv_mask & (UINT32_C(1) << (uint32_t)s)) != 0u);
            if (!seat_changed) continue;
            uint32_t stargets[SH_LOBBY_MAX_SEATS + SH_LOBBY_SPECTATORS_CAP];
            uint32_t stcnt = 0u;
            for (int32_t hs = 0; hs < rm->seat_count && hs < lm->match.num_players; hs++) {
                if (hs == s) continue;
                if (lm->seats[hs].watch_seat != s) continue;
                int32_t sidx = rm->seat_sessions[hs];
                if (sidx >= 0 && (uint32_t)sidx < srv->session_map_cap) {
                    int32_t cidx = srv->session_to_conn[sidx];
                    if (cidx >= 0 && srv->conns[cidx].active && srv->conns[cidx].state == SH_CONN_WS) {
                        stargets[stcnt++] = srv->conns[cidx].conn_id;
                    }
                }
            }
            for (uint32_t i = 0u; i < sp_cnt; i++) {
                int32_t sidx = sps[i].session_idx;
                if (rm_spec_get_watch_seat(rm, sidx) != s) continue;
                if (sidx >= 0 && (uint32_t)sidx < srv->session_map_cap) {
                    int32_t cidx = srv->session_to_conn[sidx];
                    if (cidx >= 0 && srv->conns[cidx].active && srv->conns[cidx].state == SH_CONN_WS) {
                        stargets[stcnt++] = srv->conns[cidx].conn_id;
                    }
                }
            }
            if (stcnt > 0u) {
                size_t flen = sh_live_match_emit_prep_field_json(lm, s, srv->json_tmp, srv->json_tmp_cap);
                if (flen >= srv->json_tmp_cap && json_tmp_ensure(srv, flen + 1u)) {
                    flen = sh_live_match_emit_prep_field_json(lm, s, srv->json_tmp, srv->json_tmp_cap);
                }
                if (flen > 0u && flen < srv->json_tmp_cap) {
                    if (stcnt == 1u) (void)sh_server_send_text(srv, stargets[0], srv->json_tmp, flen, false);
                    else (void)sh_server_broadcast_text(srv, stargets, stcnt, srv->json_tmp, flen, false);
                }
            }
        }
    }

    if (lm->pending_bond_plan_seat >= 0 && lm->pending_bond_plan_seat < lm->match.num_players) {
        int32_t bs = lm->pending_bond_plan_seat;
        lm->pending_bond_plan_seat = -1;
        char esc_bn[SH_LIVE_NAME_MAX * 2];
        json_escape_str(esc_bn, sizeof(esc_bn), lm->player_names[bs]);
        char nbuf[1024];
        size_t np = 0u;
        int wn = snprintf(nbuf, sizeof(nbuf),
                          "{\"t\":\"m.notice\",\"kind\":\"bondPlan\",\"playerId\":\"%s\",\"name\":\"%s\",\"bondId\":%s%s%s,\"subIds\":[",
                          lm->player_ids[bs], esc_bn,
                          lm->seat_bond_plan[bs][0] ? "\"" : "",
                          lm->seat_bond_plan[bs][0] ? lm->seat_bond_plan[bs] : "null",
                          lm->seat_bond_plan[bs][0] ? "\"" : "");
        if (wn > 0 && (size_t)wn < sizeof(nbuf)) {
            np = (size_t)wn;
            for (int32_t k = 0; k < lm->seat_bond_plan_sub_cnt[bs] && k < 4; k++) {
                int kn = snprintf(nbuf + np, sizeof(nbuf) - np, "%s\"%s\"",
                                  k > 0 ? "," : "", lm->seat_bond_plan_sub[bs][k]);
                if (kn > 0 && np + (size_t)kn < sizeof(nbuf)) np += (size_t)kn;
            }
            if (np + 2u < sizeof(nbuf)) {
                nbuf[np++] = ']'; nbuf[np++] = '}'; nbuf[np] = '\0';
                match_emit_cb_impl(srv, rm, SH_EMIT_ALL, "m.notice", nbuf, np);
            }
        }
    }

    if (lm->seat_follow_field_pending_mask != 0u) {
        uint32_t fmask = lm->seat_follow_field_pending_mask;
        lm->seat_follow_field_pending_mask = 0u;
        for (int32_t s = 0; s < lm->match.num_players && s < rm->seat_count; s++) {
            if (!(fmask & (UINT32_C(1) << (uint32_t)s))) continue;
            int32_t sidx = rm->seat_sessions[s];
            if (sidx < 0 || (uint32_t)sidx >= srv->session_map_cap) continue;
            int32_t cidx = srv->session_to_conn[sidx];
            if (cidx < 0 || !srv->conns[cidx].active || srv->conns[cidx].state != SH_CONN_WS) continue;
            int32_t tgt = lm->seats[s].watch_seat;
            if (tgt >= 0 && tgt < lm->match.num_players && tgt != s) {
                srv_send_watch_snapshot(srv, srv->conns[cidx].conn_id, lm, tgt, false, true);
            }
        }
    }

    if (lm->pending_msg_count > 0) {
        int32_t cnt = lm->pending_msg_count;
        lm->pending_msg_count = 0;
        for (int32_t mi = 0; mi < cnt; mi++) {
            const char *mj = lm->pending_msgs[mi].json;
            const char *mtype = "m.toast";
            if (strstr(mj, "\"t\":\"m.ticker\"")) mtype = "m.ticker";
            else if (strstr(mj, "\"t\":\"m.layer\"")) mtype = "m.layer";
            else if (strstr(mj, "\"t\":\"m.removed\"")) mtype = "m.removed";
            match_emit_cb_impl(srv, rm, lm->pending_msgs[mi].target_seat, mtype, mj, strlen(mj));
        }
    }

    if (lm->pending_notice_json[0] != '\0') {
        match_emit_cb_impl(srv, rm, SH_EMIT_ALL, "m.notice",
                           lm->pending_notice_json, strlen(lm->pending_notice_json));
        lm->pending_notice_json[0] = '\0';
    }

    for (int32_t rem_pass = 0; rem_pass < 2; rem_pass++) {
        int32_t kseat = (rem_pass == 0) ? sh_live_match_take_kicked_seat(lm)
                                        : sh_live_match_take_afk_removed_seat(lm);
        if (kseat >= 0 && kseat < rm->seat_count) {
            int32_t ks = rm->seat_sessions[kseat];
            const ShRoom *kr = sh_lobby_get_room(srv->lobby, rm->room_idx);
            if (srv->cfg.role == SH_ROLE_GAME_NODE && rm->prepared && kr) {
                srv_gamenode_notify_kicked(srv, kr->code, lm->cfg.match_id, lm->player_ids[kseat]);
            }
            if (ks >= 0) {
                if (srv->session_kicked && (uint32_t)ks < srv->session_map_cap) {
                    srv->session_kicked[ks] = 1u;
                }
                bool rdisp = false;
                (void)sh_lobby_leave_room(srv->lobby, ks, now_ms, &rdisp);
                if (!rdisp) broadcast_room_state(srv, rm->room_idx, now_ms);
            }
        }
    }

    if (sh_phase_is_combat(lm->phase) && lm->b_start_pending) {
        lm->b_start_pending = false;
        for (int32_t s = 0; s < lm->match.num_players; s++) {
            ShBattle *sb = (lm->phase == SH_PHASE_UNITE) ? lm->unite_battle
                                                         : (lm->battles[s] ? lm->battles[s]
                                                                           : (lm->seat_boss_partner[s] >= 0 ? lm->battles[lm->seat_boss_partner[s]] : NULL));
            if (!sb) continue;
            size_t len = sh_live_match_emit_field_json(lm, s, srv->json_tmp, srv->json_tmp_cap);
            if (len >= srv->json_tmp_cap && json_tmp_ensure(srv, len + 1u)) {
                len = sh_live_match_emit_field_json(lm, s, srv->json_tmp, srv->json_tmp_cap);
            }
            if (len > 0u && len < srv->json_tmp_cap) {
                lm->seats[s].emitted_unit_count = sb->unit_count;
                match_emit_cb_impl(srv, rm, s, "m.field", srv->json_tmp, len);
            }
        }
    }

    if (lm->pending_emote_seat >= 0 && lm->pending_emote_id[0] != '\0') {
        int32_t es = lm->pending_emote_seat;
        char eid[SH_LIVE_ID_MAX];
        snprintf(eid, sizeof(eid), "%s", lm->pending_emote_id);
        lm->pending_emote_seat = -1;
        lm->pending_emote_id[0] = '\0';
        if (es < lm->match.num_players) {
            char ebuf[256];
            int en = snprintf(ebuf, sizeof(ebuf),
                              "{\"t\":\"m.emote\",\"playerId\":\"%s\",\"id\":\"%s\",\"at\":%lld}",
                              lm->player_ids[es], eid, (long long)now_ms);
            if (en > 0 && (size_t)en < sizeof(ebuf)) {
                match_emit_cb_impl(srv, rm, SH_EMIT_ALL, "m.emote", ebuf, (size_t)en);
            }
        }
    }

    if (lm->phase == SH_PHASE_RESULT && !lm->result_emitted) {
        size_t len = sh_live_match_emit_result_json(lm, srv->json_tmp, srv->json_tmp_cap);
        if (len >= srv->json_tmp_cap && json_tmp_ensure(srv, len + 1u)) {
            len = sh_live_match_emit_result_json(lm, srv->json_tmp, srv->json_tmp_cap);
        }
        if (len > 0u && len < srv->json_tmp_cap) {
            match_emit_cb_impl(srv, rm, SH_EMIT_ALL, "m.result", srv->json_tmp, len);
            lm->result_emitted = true;
        }
    }
}

static ShLiveErr dispatch_game_json(
    ShLiveMatch *lm, int32_t seat, const ShFrameInspect *insp,
    const uint8_t *payload, size_t payload_len, int64_t now_ms)
{
    /* Normalize shorthand aliases g.lock -> g.shopLock and g.xp -> g.buyXp */
    const char *alias = NULL;
    if (insp->type_len == 6u && memcmp(insp->type_ptr, "g.lock", 6u) == 0) {
        alias = "g.shopLock";
    } else if (insp->type_len == 4u && memcmp(insp->type_ptr, "g.xp", 4u) == 0) {
        alias = "g.buyXp";
    }
    if (alias && insp->type_ptr >= payload &&
        (size_t)(insp->type_ptr - payload) + insp->type_len <= payload_len) {
        size_t prefix_len = (size_t)(insp->type_ptr - payload);
        size_t suffix_off = prefix_len + insp->type_len;
        size_t suffix_len = payload_len - suffix_off;
        size_t alias_len = strlen(alias);
        size_t new_len = prefix_len + alias_len + suffix_len;
        char stack_buf[4096];
        char *buf = (new_len < sizeof(stack_buf)) ? stack_buf : (char *)malloc(new_len + 1u);
        if (!buf) return SH_LIVE_ERR_OOM;
        memcpy(buf, payload, prefix_len);
        memcpy(buf + prefix_len, alias, alias_len);
        memcpy(buf + prefix_len + alias_len, payload + suffix_off, suffix_len);
        buf[new_len] = '\0';
        ShLiveErr err = sh_live_match_handle_json(lm, seat, buf, new_len, now_ms);
        if (buf != stack_buf) free(buf);
        return err;
    }
    return sh_live_match_handle_json(lm, seat, (const char *)payload, payload_len, now_ms);
}

/* Single-buffer broadcast of arbitrary text to all connected humans + spectators in room_idx. */
static void broadcast_room_text(ShServer *srv, int32_t room_idx, const char *utf8, size_t len) {
    const ShRoom *r = sh_lobby_get_room(srv->lobby, room_idx);
    if (!r || !utf8 || len == 0u) return;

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
        (void)sh_server_broadcast_text(srv, targets, tcount, utf8, len, false);
    }
}

static void send_room_state_to_conn(ShServer *srv, int32_t idx, int32_t room_idx, int64_t now_ms) {
    if (!sh_lobby_get_room(srv->lobby, room_idx)) return;
    int32_t json_len = sh_lobby_emit_room_state_json(
        srv->lobby, room_idx, now_ms, srv->json_tmp, srv->json_tmp_cap);
    if (json_len >= (int32_t)srv->json_tmp_cap && json_tmp_ensure(srv, (size_t)json_len + 1u)) {
        json_len = sh_lobby_emit_room_state_json(
            srv->lobby, room_idx, now_ms, srv->json_tmp, srv->json_tmp_cap);
    }
    if (json_len > 0 && (size_t)json_len < srv->json_tmp_cap) {
        (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT,
                                 (const uint8_t *)srv->json_tmp, (size_t)json_len, false);
    }
}

/* Single-buffer broadcast of room.state to all connected humans + spectators in room_idx. */
static void broadcast_room_state(ShServer *srv, int32_t room_idx, int64_t now_ms) {
    if (!sh_lobby_get_room(srv->lobby, room_idx)) return;

    int32_t json_len = sh_lobby_emit_room_state_json(
        srv->lobby, room_idx, now_ms, srv->json_tmp, srv->json_tmp_cap);
    if (json_len >= (int32_t)srv->json_tmp_cap && json_tmp_ensure(srv, (size_t)json_len + 1u)) {
        json_len = sh_lobby_emit_room_state_json(
            srv->lobby, room_idx, now_ms, srv->json_tmp, srv->json_tmp_cap);
    }
    if (json_len <= 0 || (size_t)json_len >= srv->json_tmp_cap) return;

    broadcast_room_text(srv, room_idx, srv->json_tmp, (size_t)json_len);
}

static bool type_eq(const ShFrameInspect *insp, const char *lit) {
    size_t n = strlen(lit);
    return insp->type_len == n && memcmp(insp->type_ptr, lit, n) == 0;
}

static bool js_get_id_u32(const uint8_t *buf, size_t len, const char *key, uint32_t *out) {
    int64_t iv = 0;
    if (js_get_i64(buf, len, key, &iv) && iv > 0) {
        *out = (uint32_t)iv;
        return true;
    }
    char s[48];
    if (js_get_string(buf, len, key, s, sizeof(s)) && s[0] != '\0') {
        const char *p = s;
        while (*p && (*p < '0' || *p > '9')) p++;
        if (*p >= '0' && *p <= '9') {
            uint64_t acc = 0u;
            while (*p >= '0' && *p <= '9') {
                acc = acc * 10u + (uint64_t)(*p - '0');
                p++;
            }
            if (acc > 0u) {
                *out = (uint32_t)acc;
                return true;
            }
        }
    }
    return false;
}

static const char *mm_reason_to_str(uint8_t reason) {
    switch (reason) {
        case SH_MM_REASON_CANCELLED:            return "cancelled";
        case SH_MM_REASON_DISCONNECTED:         return "disconnected";
        case SH_MM_REASON_EXPIRED:              return "expired";
        case SH_MM_REASON_UNAVAILABLE:          return "unavailable";
        case SH_MM_REASON_CONFIRMATION_TIMEOUT: return "confirmation_timeout";
        case SH_MM_REASON_ALLOCATION_FAILED:    return "allocation_failed";
        case SH_MM_REASON_ALLOCATION_TIMEOUT:   return "allocation_timeout";
        case SH_MM_REASON_PEER_CANCELLED:       return "peer_cancelled";
        case SH_MM_REASON_PEER_DISCONNECTED:    return "peer_disconnected";
        case SH_MM_REASON_PEER_LEFT:            return "peer_left";
        case SH_MM_REASON_MAINTENANCE:          return "maintenance";
        case SH_MM_REASON_SHUTDOWN:             return "shutdown";
        default:                                return NULL;
    }
}

static const char *mm_non_default_version_str(uint32_t version_hash) {
    static const char *const k_vers[] = {
        "act2autochess@V2_1",
        "act1autochess",
        "act1autochess@V1_1",
        "act3autochess@V3_1"
    };
    for (size_t i = 0u; i < sizeof(k_vers) / sizeof(k_vers[0]); i++) {
        if (srv_fnv1a_32(k_vers[i], strlen(k_vers[i])) == version_hash) {
            return k_vers[i];
        }
    }
    return NULL;
}

static size_t mm_format_party_extras(
    const ShMmParty *p, bool include_reason, char *buf, size_t cap)
{
    size_t pos = 0u;
    if (!p || !buf || cap == 0u) return 0u;
    buf[0] = '\0';
    pos += (size_t)snprintf(buf + pos, cap - pos, ",\"joinedAt\":%lld", (long long)p->joined_at_ms);
    const char *vstr = mm_non_default_version_str(p->version_hash);
    if (vstr && pos < cap) {
        pos += (size_t)snprintf(buf + pos, cap - pos, ",\"version\":\"%s\"", vstr);
    }
    if (p->cap_count > 1u && pos < cap) {
        pos += (size_t)snprintf(buf + pos, cap - pos, ",\"capacities\":[");
        for (uint8_t ci = 0u; ci < p->cap_count && ci < SH_MM_MAX_CAPS && pos < cap; ci++) {
            pos += (size_t)snprintf(buf + pos, cap - pos, "%s%u", ci ? "," : "", (unsigned)p->caps[ci]);
        }
        if (pos < cap) pos += (size_t)snprintf(buf + pos, cap - pos, "]");
    }
    if (p->asked_mask != SH_RULE_WILDCARD_MASK && pos < cap) {
        pos += (size_t)snprintf(buf + pos, cap - pos, ",\"rules\":[");
        bool first = true;
        if ((p->asked_mask & SH_RULE_STANDARD) != 0u && pos < cap) {
            pos += (size_t)snprintf(buf + pos, cap - pos, "%s\"standard\"", first ? "" : ",");
            first = false;
        }
        if ((p->asked_mask & SH_RULE_EXPERIMENTAL) != 0u && pos < cap) {
            pos += (size_t)snprintf(buf + pos, cap - pos, "%s\"experimental\"", first ? "" : ",");
            first = false;
        }
        if ((p->asked_mask & SH_RULE_CUSTOM) != 0u && pos < cap) {
            pos += (size_t)snprintf(buf + pos, cap - pos, "%s\"custom\"", first ? "" : ",");
            first = false;
        }
        if (pos < cap) pos += (size_t)snprintf(buf + pos, cap - pos, "]");
    }
    if (p->has_custom_config && pos < cap) {
        char cfg_json[512];
        sh_lobby_format_experimental_json(
            p->exp_flags, SH_ROOM_COOP, SH_LOBBY_DEFAULT_CAPACITY,
            p->enemy_hp_mul_x100, p->enemy_atk_mul_x100,
            p->enemy_hp_plan, p->enemy_hp_plan_len,
            cfg_json, sizeof(cfg_json));
        pos += (size_t)snprintf(buf + pos, cap - pos, ",\"config\":%s", cfg_json);
    }
    if (p->is_room_party && p->room_code_key != 0u && pos < cap) {
        char rcode[8];
        sh_room_code_unpack(p->room_code_key, rcode);
        pos += (size_t)snprintf(buf + pos, cap - pos, ",\"partyRoomCode\":\"%s\"", rcode);
    }
    if (include_reason && p->last_reason != SH_MM_REASON_NONE && pos < cap) {
        const char *rs = mm_reason_to_str(p->last_reason);
        if (rs) {
            pos += (size_t)snprintf(buf + pos, cap - pos, ",\"reason\":\"%s\"", rs);
        }
    }
    return pos;
}

static void notify_mm_offer_state(ShServer *srv, int32_t offer_idx, bool send_legacy_offer) {
    const ShMmOffer *off = sh_mm_get_offer(srv->mm, offer_idx);
    if (!off || !off->active) return;

    const char *dstr = diff_to_str(off->difficulty);
    char off_exp[512];
    sh_lobby_format_experimental_json(
        off->exp_flags, SH_ROOM_COOP, off->required,
        off->enemy_hp_mul_x100, off->enemy_atk_mul_x100,
        off->enemy_hp_plan, off->enemy_hp_plan_len,
        off_exp, sizeof(off_exp));

    char acards[2048];
    size_t acp = 0u;
    acards[acp++] = '[';
    bool first_ac = true;
    for (uint8_t pi = 0; pi < off->party_count; pi++) {
        const ShMmParty *ap = sh_mm_get_party(srv->mm, off->party_idxs[pi]);
        if (!ap || !ap->active) continue;
        for (uint8_t mi = 0; mi < ap->size; mi++) {
            if (!ap->member_accepted[mi]) continue;
            int32_t asidx = sh_lobby_find_session_by_id(srv->lobby, ap->member_session_ids[mi]);
            const ShSession *as = (asidx >= 0) ? sh_lobby_get_session(srv->lobby, asidx) : NULL;
            if (!as) continue;
            char esc_n[SH_PLAYER_NAME_MAX * 2];
            json_escape_str(esc_n, sizeof(esc_n), as->name);
            int wn = 0;
            if (as->card.has_card) {
                char esc_ch[96], esc_av[96], esc_lk[128], esc_al[128];
                json_escape_str(esc_ch, sizeof(esc_ch), as->card.char_id);
                json_escape_str(esc_av, sizeof(esc_av), as->card.avatar);
                json_escape_str(esc_lk, sizeof(esc_lk), as->card.look);
                json_escape_str(esc_al, sizeof(esc_al), as->card.avatar_look);
                wn = snprintf(acards + acp, sizeof(acards) - acp,
                              "%s{\"name\":\"%s\",\"card\":{\"charId\":\"%s\",\"avatar\":\"%s\",\"look\":\"%s\",\"avatarLook\":\"%s\",\"trophies\":%u}}",
                              first_ac ? "" : ",", esc_n, esc_ch, esc_av, esc_lk, esc_al, (unsigned)as->card.trophies);
            } else {
                wn = snprintf(acards + acp, sizeof(acards) - acp, "%s{\"name\":\"%s\",\"card\":null}",
                              first_ac ? "" : ",", esc_n);
            }
            if (wn > 0 && acp + (size_t)wn + 2u < sizeof(acards)) {
                acp += (size_t)wn;
                first_ac = false;
            }
        }
    }
    acards[acp++] = ']';
    acards[acp] = '\0';

    for (uint8_t pi = 0; pi < off->party_count; pi++) {
        const ShMmParty *p = sh_mm_get_party(srv->mm, off->party_idxs[pi]);
        if (!p || !p->active) continue;
        char extras[768];
        mm_format_party_extras(p, false, extras, sizeof(extras));
        for (uint8_t mi = 0; mi < p->size; mi++) {
            uint32_t sid = p->member_session_ids[mi];
            int32_t sidx = sh_lobby_find_session_by_id(srv->lobby, sid);
            if (sidx < 0 || (uint32_t)sidx >= srv->session_map_cap) continue;
            int32_t cidx = srv->session_to_conn[sidx];
            if (cidx < 0 || !srv->conns[cidx].active) continue;

            char qst[4096];
            int qn = snprintf(
                qst, sizeof(qst),
                "{\"t\":\"queue.state\",\"state\":\"offered\",\"offerId\":\"o%u\",\"ticketId\":\"t%u\","
                "\"difficulty\":\"%s\",\"required\":%u,\"acceptedCount\":%u,\"accepted\":%s,"
                "\"acceptedCards\":%s,\"experimental\":%s,\"deadline\":%lld,\"expiresAt\":%lld%s}",
                off->offer_id, p->member_ticket_ids[mi], dstr,
                (unsigned)off->required, (unsigned)off->accepted_count,
                p->member_accepted[mi] ? "true" : "false",
                acards,
                off_exp,
                (long long)off->deadline_ms, (long long)off->deadline_ms, extras);
            if (qn > 0 && (size_t)qn < sizeof(qst)) {
                (void)conn_send_ws_frame(srv, cidx, SH_WS_OP_TEXT, (const uint8_t *)qst, (size_t)qn, false);
            }
            if (send_legacy_offer) {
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
}

static void notify_mm_offer(ShServer *srv, int32_t offer_idx) {
    notify_mm_offer_state(srv, offer_idx, true);
}

static void conn_rl_init(ShServer *srv, ShConn *c, int64_t now_ms) {
    const ShRateLimitConfig *rcfg = srv->cfg.has_rate_limit_cfg ? &srv->cfg.rate_limit_cfg : NULL;
    sh_ratelimit_init(&c->rl, (uint64_t)now_ms, rcfg);
    c->rl_gen_tokens = (double)(rcfg ? rcfg->rate_burst : (uint16_t)SH_NET_RATE_BURST);
    c->rl_heavy_tokens = (double)(rcfg ? rcfg->heavy_burst : (uint16_t)SH_NET_HEAVY_BURST);
    c->rl_gen_last_ms = now_ms;
    c->rl_heavy_last_ms = now_ms;
    c->rl_drops = 0u;
    c->rl_drop_win_ms = now_ms;
}

static ShRateLimitResult conn_rl_take_general(ShServer *srv, ShConn *c, int64_t now_ms) {
    if (srv->cfg.disable_rate_limit) return SH_RL_ALLOW;
    const ShRateLimitConfig *rcfg = srv->cfg.has_rate_limit_cfg ? &srv->cfg.rate_limit_cfg : NULL;
    double rate = (double)(rcfg ? rcfg->rate_per_sec : (uint16_t)SH_NET_RATE_PER_SEC) / 1000.0;
    double burst = (double)(rcfg ? rcfg->rate_burst : (uint16_t)SH_NET_RATE_BURST);
    uint32_t abuse_lim = rcfg ? rcfg->abuse_drops_per_sec : (uint32_t)SH_NET_ABUSE_DROPS_PER_SEC;
    if (now_ms > c->rl_gen_last_ms) {
        c->rl_gen_tokens += (double)(now_ms - c->rl_gen_last_ms) * rate;
        if (c->rl_gen_tokens > burst) c->rl_gen_tokens = burst;
        c->rl_gen_last_ms = now_ms;
    }
    if (c->rl_gen_tokens >= 1.0) {
        c->rl_gen_tokens -= 1.0;
        return SH_RL_ALLOW;
    }
    if (now_ms >= c->rl_drop_win_ms && (now_ms - c->rl_drop_win_ms) >= 1000) {
        c->rl_drop_win_ms = now_ms;
        c->rl_drops = 0u;
    }
    c->rl_drops++;
    if (c->rl_drops > abuse_lim) return SH_RL_CLOSE_ABUSE;
    return SH_RL_DENY_GENERAL;
}

static bool conn_rl_take_heavy(ShServer *srv, ShConn *c, int64_t now_ms) {
    if (srv->cfg.disable_rate_limit) return true;
    const ShRateLimitConfig *rcfg = srv->cfg.has_rate_limit_cfg ? &srv->cfg.rate_limit_cfg : NULL;
    double rate = (double)(rcfg ? rcfg->heavy_per_sec : (uint16_t)SH_NET_HEAVY_PER_SEC) / 1000.0;
    double burst = (double)(rcfg ? rcfg->heavy_burst : (uint16_t)SH_NET_HEAVY_BURST);
    if (now_ms > c->rl_heavy_last_ms) {
        c->rl_heavy_tokens += (double)(now_ms - c->rl_heavy_last_ms) * rate;
        if (c->rl_heavy_tokens > burst) c->rl_heavy_tokens = burst;
        c->rl_heavy_last_ms = now_ms;
    }
    if (c->rl_heavy_tokens >= 1.0) {
        c->rl_heavy_tokens -= 1.0;
        return true;
    }
    return false;
}

static void srv_send_queue_state_for_session(ShServer *srv, int32_t cidx, uint32_t session_id) {
    if (!srv || cidx < 0 || !srv->conns[cidx].active || !srv->mm) return;
    int32_t pidx = (session_id != 0u) ? sh_mm_find_party_by_session(srv->mm, session_id) : -1;
    const ShMmParty *p = (pidx >= 0) ? sh_mm_get_party(srv->mm, pidx) : NULL;
    if (p && p->active && p->offer_idx >= 0) {
        notify_mm_offer_state(srv, p->offer_idx, true);
        return;
    }
    if (p && p->active && p->offer_idx < 0) {
        uint32_t tid = 0u;
        for (uint8_t mi = 0; mi < p->size; mi++) {
            if (p->member_session_ids[mi] == session_id) { tid = p->member_ticket_ids[mi]; break; }
        }
        uint32_t max_pop = 0u;
        uint32_t pops[SH_DIFF_COUNT];
        for (uint8_t di = 0; di < p->diff_count && di < SH_DIFF_COUNT; di++) {
            pops[di] = sh_mm_waiting_population(
                srv->mm, p->matchmaking_ver, p->version_hash, p->diffs[di], p->caps[0]);
            if (pops[di] > max_pop) max_pop = pops[di];
        }
        const char *diff_s = diff_to_str(p->diffs[0]);
        uint32_t req_seats = (p->caps[0] > 0u) ? p->caps[0] : 4u;
        char multi_frag[256];
        multi_frag[0] = '\0';
        if (p->diff_count > 1u) {
            size_t mp = 0u;
            mp += (size_t)snprintf(multi_frag + mp, sizeof(multi_frag) - mp, ",\"difficulties\":[");
            for (uint8_t di = 0; di < p->diff_count && di < SH_DIFF_COUNT; di++) {
                mp += (size_t)snprintf(multi_frag + mp, sizeof(multi_frag) - mp, "%s\"%s\"",
                                       di ? "," : "", diff_to_str(p->diffs[di]));
            }
            mp += (size_t)snprintf(multi_frag + mp, sizeof(multi_frag) - mp, "],\"waitingCounts\":[");
            for (uint8_t di = 0; di < p->diff_count && di < SH_DIFF_COUNT; di++) {
                mp += (size_t)snprintf(multi_frag + mp, sizeof(multi_frag) - mp, "%s%u",
                                       di ? "," : "", pops[di]);
            }
            (void)snprintf(multi_frag + mp, sizeof(multi_frag) - mp, "]");
        }
        char extras[768];
        mm_format_party_extras(p, true, extras, sizeof(extras));
        char qst[1536];
        int qn = snprintf(
            qst, sizeof(qst),
            "{\"t\":\"queue.state\",\"state\":\"queued\",\"ticketId\":\"t%u\","
            "\"partyId\":%u,\"difficulty\":\"%s\",\"required\":%u,"
            "\"waitingCount\":%u,\"partySize\":%u,"
            "\"deadline\":%lld,\"expiresAt\":%lld%s%s}",
            tid, p->party_id, diff_s, req_seats,
            max_pop, (unsigned)p->size,
            (long long)p->expires_at_ms, (long long)p->expires_at_ms, multi_frag, extras);
        if (qn > 0 && (size_t)qn < sizeof(qst)) {
            (void)conn_send_ws_frame(srv, cidx, SH_WS_OP_TEXT, (const uint8_t *)qst, (size_t)qn, false);
        }
    } else {
        static const char idle_q[] = "{\"t\":\"queue.state\",\"state\":\"idle\",\"ticketId\":null,\"required\":4}";
        (void)conn_send_ws_frame(srv, cidx, SH_WS_OP_TEXT, (const uint8_t *)idle_q, sizeof(idle_q) - 1u, false);
    }
}

static uint32_t mm_party_diff_mask(const ShMmParty *p) {
    uint32_t m = 0u;
    if (!p) return 0u;
    for (uint8_t di = 0u; di < p->diff_count && di < SH_DIFF_COUNT; di++) {
        m |= (UINT32_C(1) << p->diffs[di]);
    }
    return m;
}

static void srv_refresh_queued_peers(ShServer *srv, uint32_t exclude_party_id, uint32_t diff_mask) {
    if (!srv || !srv->mm) return;
    for (uint32_t ci = 0u; ci < srv->max_conns; ci++) {
        ShConn *cn = &srv->conns[ci];
        if (!cn->active || cn->state != SH_CONN_WS || cn->session_id == 0u) continue;
        int32_t pidx = sh_mm_find_party_by_session(srv->mm, cn->session_id);
        if (pidx < 0) continue;
        const ShMmParty *p = sh_mm_get_party(srv->mm, pidx);
        if (p && p->active && p->offer_idx < 0 && p->party_id != exclude_party_id) {
            if (diff_mask == 0u || (mm_party_diff_mask(p) & diff_mask) != 0u) {
                srv_send_queue_state_for_session(srv, (int32_t)ci, cn->session_id);
            }
        }
    }
}

static void handle_ws_text(
    ShServer *srv, int32_t idx, const uint8_t *payload, size_t payload_len, int64_t now_ms)
{
    ShConn *c = &srv->conns[idx];
    if (!c->active) return;

    if (srv->cfg.role == SH_ROLE_INGRESS && srv->coord_host[0]) {
        /* Ingress client frame routing (after lane unwrap if any):
         * g.* -> bound game-node WS, everything else -> coordinator mux link */
        ShFrameInspect rinsp;
        sh_net_inspect_frame(payload, payload_len, &rinsp);
        bool is_game_msg = rinsp.valid_object && rinsp.has_type &&
                           ((rinsp.type_len >= 2u &&
                             (rinsp.type_ptr[0] == 'g' || rinsp.type_ptr[0] == 'b') &&
                             rinsp.type_ptr[1] == '.') ||
                            type_eq(&rinsp, "ping") ||
                            type_eq(&rinsp, "state.resync") ||
                            type_eq(&rinsp, "room.aiRequest") ||
                            type_eq(&rinsp, "room.aiVote") ||
                            type_eq(&rinsp, "room.rerollSetup") ||
                            type_eq(&rinsp, "room.cancelReroll"));
        bool is_dual_sync = rinsp.valid_object && rinsp.has_type &&
                            (type_eq(&rinsp, "room.loadout") || type_eq(&rinsp, "room.skins"));
        bool is_g_leave = rinsp.valid_object && rinsp.has_type && type_eq(&rinsp, "g.leave");
        bool game_bound = (c->game_conn_idx >= 0 &&
                           (uint32_t)c->game_conn_idx < srv->max_conns &&
                           srv->conns[c->game_conn_idx].active);
        if ((is_game_msg || is_dual_sync) && game_bound) {
            (void)conn_send_ws_frame(srv, c->game_conn_idx, SH_WS_OP_TEXT, payload, payload_len, false);
            /* For g.leave during an active match: also silently leave room on coordinator so
             * spectators & left players are immediately detached from the room and can join another. */
            if (is_g_leave &&
                srv->coord_link_idx >= 0 &&
                (uint32_t)srv->coord_link_idx < srv->max_conns &&
                srv->conns[srv->coord_link_idx].active) {
                static const char leave_sync[] = "{\"t\":\"room.leave\",\"_nook\":true}";
                uint8_t lbuf[128];
                size_t elen = sh_link_encode_data(lbuf, sizeof(lbuf), c->conn_id,
                                                  (const uint8_t *)leave_sync, sizeof(leave_sync) - 1u);
                if (elen > 0u) {
                    (void)conn_send_ws_frame(srv, srv->coord_link_idx, SH_WS_OP_BIN, lbuf, elen, false);
                }
            }
            /* For room.loadout / room.skins during an active match: also persist on coordinator silently */
            if (is_dual_sync && payload_len >= 2u && payload[0] == '{' &&
                srv->coord_link_idx >= 0 &&
                (uint32_t)srv->coord_link_idx < srv->max_conns &&
                srv->conns[srv->coord_link_idx].active) {
                static const char nook_tag[] = "\"_nook\":true,";
                size_t tag_len = sizeof(nook_tag) - 1u;
                size_t sp_len = payload_len + tag_len;
                uint8_t *sp_buf = (uint8_t *)malloc(sp_len + 32u);
                if (sp_buf) {
                    sp_buf[0] = '{';
                    memcpy(sp_buf + 1u, nook_tag, tag_len);
                    memcpy(sp_buf + 1u + tag_len, payload + 1u, payload_len - 1u);
                    uint8_t *ebuf = (uint8_t *)malloc(sp_len + 32u);
                    if (ebuf) {
                        size_t elen = sh_link_encode_data(ebuf, sp_len + 32u, c->conn_id, sp_buf, sp_len);
                        if (elen > 0u) {
                            (void)conn_send_ws_frame(srv, srv->coord_link_idx, SH_WS_OP_BIN, ebuf, elen, false);
                        }
                        free(ebuf);
                    }
                    free(sp_buf);
                }
            }
        } else if (srv->coord_link_idx >= 0 &&
                   (uint32_t)srv->coord_link_idx < srv->max_conns &&
                   srv->conns[srv->coord_link_idx].active) {
            size_t need = payload_len + 32u;
            uint8_t stack_b[4096];
            uint8_t *ebuf = (need <= sizeof(stack_b)) ? stack_b : (uint8_t *)malloc(need);
            if (ebuf) {
                size_t elen = sh_link_encode_data(ebuf, need, c->conn_id, payload, payload_len);
                if (elen > 0u) {
                    (void)conn_send_ws_frame(srv, srv->coord_link_idx, SH_WS_OP_BIN, ebuf, elen, false);
                }
                if (ebuf != stack_b) free(ebuf);
            }
        }
        return;
    }

    ShFrameInspect insp;
    sh_net_inspect_frame(payload, payload_len, &insp);

    if (!srv->cfg.disable_rate_limit) {
        ShRateLimitResult rr = conn_rl_take_general(srv, c, now_ms);
        if (rr == SH_RL_CLOSE_ABUSE) {
            srv->stats.rate_drops++;
            srv->stats.abuse_closes++;
            conn_send_ws_close(srv, idx, 1008u, "rate limit abuse");
            conn_close(srv, idx);
            return;
        }
        if (rr != SH_RL_ALLOW) {
            srv->stats.rate_drops++;
            send_err_json(srv, idx, "RATE", "rate limited", &insp);
            return;
        }
    }

    if (!insp.valid_utf8 || !insp.valid_object || !insp.has_type) {
        send_err_json(srv, idx, "BAD_MSG", "invalid json object", &insp);
        return;
    }

    /* ---- net.q (fire-and-forget browser telemetry; aggregated into /healthz netq) ---- */
    if (type_eq(&insp, "net.q")) {
        if (c->session_idx >= 0 && (c->last_netq_ms < 0 || now_ms - c->last_netq_ms >= 30000)) {
            char dev[16] = "desktop";
            int64_t lanes = 1, sec = 60;
            (void)js_get_string(payload, payload_len, "dev", dev, sizeof(dev));
            (void)js_get_i64(payload, payload_len, "lanes", &lanes);
            (void)js_get_i64(payload, payload_len, "sec", &sec);
            if (lanes < 1) lanes = 1;
            if (lanes > 8) lanes = 8;
            if (sec < 1) sec = 1;
            if (sec > 3600) sec = 3600;
            c->last_netq_ms = now_ms;
            srv->netq_reports++;
            ShNetQGroup *grp = NULL;
            for (uint32_t gi = 0u; gi < srv->netq_group_count; gi++) {
                if (strcmp(srv->netq_groups[gi].isp, "unknown") == 0 &&
                    strcmp(srv->netq_groups[gi].device, dev) == 0 &&
                    srv->netq_groups[gi].lanes == (uint8_t)lanes) {
                    grp = &srv->netq_groups[gi];
                    break;
                }
            }
            if (!grp && srv->netq_group_count < 64u) {
                grp = &srv->netq_groups[srv->netq_group_count++];
                memset(grp, 0, sizeof(*grp));
                snprintf(grp->isp, sizeof(grp->isp), "%s", "unknown");
                snprintf(grp->device, sizeof(grp->device), "%.15s", dev);
                grp->lanes = (uint8_t)lanes;
            }
            if (grp) {
                grp->seconds += (uint32_t)sec;
                grp->reports++;
            }
        }
        return;
    }

    /* ---- ping -> pong ---- */
    if (type_eq(&insp, "ping")) {
        if (!srv->perf.ready) srv_perf_sample(srv, now_ms, true);
        char resp[8192];
        size_t pos = 0u;
        int n = snprintf(resp, sizeof(resp), "{\"t\":\"pong\"");
        if (n <= 0 || (size_t)n >= sizeof(resp)) return;
        pos = (size_t)n;

        if (insp.has_rid && insp.rid_raw_len > 0u && insp.rid_raw_len < 64u) {
            n = snprintf(resp + pos, sizeof(resp) - pos, ",\"rid\":%.*s",
                         (int)insp.rid_raw_len, (const char *)insp.rid_raw_ptr);
            if (n > 0 && pos + (size_t)n < sizeof(resp)) pos += (size_t)n;
        }
        const uint8_t *c_val = NULL;
        size_t c_len = 0u;
        if (js_find_field(payload, payload_len, "c", &c_val, &c_len) && c_len > 0u && c_len < 64u) {
            n = snprintf(resp + pos, sizeof(resp) - pos, ",\"c\":%.*s",
                         (int)c_len, (const char *)c_val);
            if (n > 0 && pos + (size_t)n < sizeof(resp)) pos += (size_t)n;
        }
        int64_t ts_val = 0;
        if (js_get_i64(payload, payload_len, "ts", &ts_val)) {
            n = snprintf(resp + pos, sizeof(resp) - pos, ",\"ts\":%lld", (long long)ts_val);
            if (n > 0 && pos + (size_t)n < sizeof(resp)) pos += (size_t)n;
        }
        const char *load_state = srv_is_valid_load_state(srv->perf.load_state)
                                     ? srv->perf.load_state
                                     : "normal";
        int64_t age = now_ms - srv->perf.sampled_at_ms;
        if (age < 0) age = 0;
        if (age > SH_SRV_TELEMETRY_STALE_MS) age = SH_SRV_TELEMETRY_STALE_MS;
        char ldetails[256];
        int ld_n = srv_format_load_details_json(
            srv->perf.window_ms, (int32_t)age,
            srv->perf.cpu_percent, srv->perf.rss_mib, srv->perf.heap_mib,
            srv->perf.elu_percent, srv->perf.p95_ms, srv->perf.p99_ms,
            ldetails, sizeof(ldetails));
        char cload[6144];
        int cl_n = srv_format_cluster_load_json(srv, now_ms, cload, sizeof(cload));

        n = snprintf(resp + pos, sizeof(resp) - pos, ",\"loadState\":\"%s\"", load_state);
        if (n > 0 && pos + (size_t)n < sizeof(resp)) pos += (size_t)n;
        if (ld_n > 0 && (size_t)ld_n < sizeof(ldetails)) {
            n = snprintf(resp + pos, sizeof(resp) - pos, ",\"loadDetails\":%s", ldetails);
            if (n > 0 && pos + (size_t)n < sizeof(resp)) pos += (size_t)n;
        }
        if (cl_n > 0 && (size_t)cl_n < sizeof(cload)) {
            n = snprintf(resp + pos, sizeof(resp) - pos, ",\"clusterLoad\":%s", cload);
            if (n > 0 && pos + (size_t)n < sizeof(resp)) pos += (size_t)n;
        }
        n = snprintf(resp + pos, sizeof(resp) - pos, ",\"s\":%lld}", (long long)now_ms);
        if (n > 0 && pos + (size_t)n < sizeof(resp)) {
            pos += (size_t)n;
            (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)resp, pos, false);
        }
        return;
    }

    /* ---- cluster.bind (game-node WS /_cluster/game admission bind) ---- */
    if (type_eq(&insp, "cluster.bind")) {
        char ticket[SH_TICKET_MAX_BYTES + 1u];
        if (!srv->has_cluster_auth ||
            !js_get_string(payload, payload_len, "ticket", ticket, sizeof(ticket)) ||
            ticket[0] == '\0') {
            send_err_json(srv, idx, "BAD_TICKET", "missing or invalid ticket", &insp);
            return;
        }
        size_t tlen = strlen(ticket);
        ShRoomMatch *matched_rm = NULL;
        int32_t matched_seat = -1;
        bool matched_spec = false;
        for (uint32_t ridx = 0u; ridx < srv->room_match_cap; ridx++) {
            ShRoomMatch *cand = &srv->room_matches[ridx];
            if (!cand->lm || !cand->prepared) continue;
            ShTicketPayload tp;
            for (int32_t ms = 0; ms < cand->seat_count && ms < SH_MAX_PLAYER_CAPACITY; ms++) {
                if (!cand->seat_ticket_valid[ms]) continue;
                if (sh_ticket_verify(&srv->ticket_auth, ticket, tlen, &cand->seat_ticket_claims[ms], now_ms, &tp)) {
                    matched_rm = cand;
                    matched_seat = ms;
                    break;
                }
            }
            if (matched_rm) break;
            if (cand->spec_ticket_valid &&
                sh_ticket_verify(&srv->ticket_auth, ticket, tlen, &cand->spec_ticket_claims, now_ms, &tp)) {
                matched_rm = cand;
                matched_seat = -1;
                matched_spec = true;
                break;
            }
            if (!cand->cluster_bound &&
                sh_ticket_verify(&srv->ticket_auth, ticket, tlen, &cand->ticket_claims, now_ms, &tp)) {
                matched_rm = cand;
                matched_seat = 0;
                break;
            }
        }
        if (!matched_rm || (!matched_spec && matched_seat < 0)) {
            send_err_json(srv, idx, "BAD_TICKET", "invalid or expired ticket", &insp);
            return;
        }

        if (matched_spec) {
            const ShRoom *mr = sh_lobby_get_room(srv->lobby, matched_rm->room_idx);
            if (!mr) {
                send_err_json(srv, idx, "INTERNAL", "prepared room unavailable", &insp);
                return;
            }
            char spid[SH_PLAYER_ID_MAX];
            snprintf(spid, sizeof(spid), "spec_%u_%u", matched_rm->lm->cfg.match_id, c->conn_id);
            ShLobbyErr serr = SH_LOBBY_OK;
            int32_t sp_sidx = sh_lobby_register_session(srv->lobby, spid, "Spectator", 0u, false, now_ms, &serr);
            if (serr != SH_LOBBY_OK || sp_sidx < 0 || !session_map_ensure(srv, sp_sidx)) {
                send_err_json(srv, idx, "INTERNAL", "spectator session unavailable", &insp);
                return;
            }
            (void)sh_lobby_spectate(srv->lobby, sp_sidx, mr->code_key);
            const ShSession *sps = sh_lobby_get_session(srv->lobby, sp_sidx);
            c->session_idx = sp_sidx;
            c->session_id = sps ? sps->session_id : 0u;
            srv->session_to_conn[sp_sidx] = idx;
            rm_spec_set_watch_seat(matched_rm, sp_sidx, 0);

            uint32_t mid = matched_rm->lm->cfg.match_id;
            char bmsg[256];
            int bn = (insp.has_rid && insp.rid_raw_len > 0u && insp.rid_raw_len < 64u)
                         ? snprintf(bmsg, sizeof(bmsg),
                                    "{\"t\":\"cluster.bound\",\"matchId\":%u,\"seat\":-1,\"rid\":%.*s}",
                                    mid, (int)insp.rid_raw_len, (const char *)insp.rid_raw_ptr)
                         : snprintf(bmsg, sizeof(bmsg),
                                    "{\"t\":\"cluster.bound\",\"matchId\":%u,\"seat\":-1}", mid);
            if (bn > 0 && (size_t)bn < sizeof(bmsg)) {
                (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)bmsg, (size_t)bn, false);
            }
            char smsg[128];
            int sn = snprintf(smsg, sizeof(smsg), "{\"t\":\"cluster.started\",\"matchId\":%u}", mid);
            if (sn > 0 && (size_t)sn < sizeof(smsg)) {
                (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)smsg, (size_t)sn, false);
            }
            size_t plen = sh_live_match_emit_public_json(matched_rm->lm, now_ms, srv->json_tmp, srv->json_tmp_cap);
            if (plen >= srv->json_tmp_cap && json_tmp_ensure(srv, plen + 1u)) {
                plen = sh_live_match_emit_public_json(matched_rm->lm, now_ms, srv->json_tmp, srv->json_tmp_cap);
            }
            if (plen > 0u && plen < srv->json_tmp_cap) {
                (void)sh_server_send_text(srv, c->conn_id, srv->json_tmp, plen, false);
            }
            if (sh_phase_is_combat(matched_rm->lm->phase)) {
                size_t flen = sh_live_match_emit_field_json(matched_rm->lm, 0, srv->json_tmp, srv->json_tmp_cap);
                if (flen >= srv->json_tmp_cap && json_tmp_ensure(srv, flen + 1u)) {
                    flen = sh_live_match_emit_field_json(matched_rm->lm, 0, srv->json_tmp, srv->json_tmp_cap);
                }
                if (flen > 0u && flen < srv->json_tmp_cap) {
                    (void)sh_server_send_text(srv, c->conn_id, srv->json_tmp, flen, false);
                }
            } else if (matched_rm->lm->phase == SH_PHASE_PREP) {
                size_t flen = sh_live_match_emit_prep_field_json(matched_rm->lm, 0, srv->json_tmp, srv->json_tmp_cap);
                if (flen >= srv->json_tmp_cap && json_tmp_ensure(srv, flen + 1u)) {
                    flen = sh_live_match_emit_prep_field_json(matched_rm->lm, 0, srv->json_tmp, srv->json_tmp_cap);
                }
                if (flen > 0u && flen < srv->json_tmp_cap) {
                    (void)sh_server_send_text(srv, c->conn_id, srv->json_tmp, flen, false);
                }
            }
            return;
        }

        int32_t sidx = matched_rm->seat_sessions[matched_seat];
        if (sidx < 0 || !session_map_ensure(srv, sidx)) {
            send_err_json(srv, idx, "INTERNAL", "prepared seat unavailable", &insp);
            return;
        }
        /* If this seat was previously bound to an old socket (reconnect), unbind old socket cleanly */
        int32_t old_cidx = srv->session_to_conn[sidx];
        if (old_cidx >= 0 && old_cidx != idx && (uint32_t)old_cidx < srv->max_conns && srv->conns[old_cidx].active) {
            srv->conns[old_cidx].session_idx = -1;
            srv->conns[old_cidx].session_id = 0u;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, sidx);
        c->session_idx = sidx;
        c->session_id = s ? s->session_id : 0u;
        srv->session_to_conn[sidx] = idx;
        matched_rm->cluster_bound = true;
        sh_live_match_bind_socket(matched_rm->lm, matched_seat, c->conn_id);
        sh_live_match_set_connected(matched_rm->lm, matched_seat, true, false, now_ms);

        uint32_t mid = matched_rm->lm->cfg.match_id;
        char bmsg[256];
        int bn = (insp.has_rid && insp.rid_raw_len > 0u && insp.rid_raw_len < 64u)
                     ? snprintf(bmsg, sizeof(bmsg),
                                "{\"t\":\"cluster.bound\",\"matchId\":%u,\"seat\":%d,\"rid\":%.*s}",
                                mid, matched_seat, (int)insp.rid_raw_len, (const char *)insp.rid_raw_ptr)
                     : snprintf(bmsg, sizeof(bmsg),
                                "{\"t\":\"cluster.bound\",\"matchId\":%u,\"seat\":%d}", mid, matched_seat);
        if (bn > 0 && (size_t)bn < sizeof(bmsg)) {
            (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)bmsg, (size_t)bn, false);
        }

        char smsg[128];
        int sn = snprintf(smsg, sizeof(smsg), "{\"t\":\"cluster.started\",\"matchId\":%u}", mid);
        if (sn > 0 && (size_t)sn < sizeof(smsg)) {
            (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)smsg, (size_t)sn, false);
        }

        matched_rm->lm->dirty_public = true;
        matched_rm->lm->dirty_private_mask |= (UINT32_C(1) << (uint32_t)matched_seat);
        flush_match_dirty(srv, matched_rm, now_ms);
        if (sh_phase_is_combat(matched_rm->lm->phase)) {
            int32_t ws = matched_rm->lm->seats[matched_seat].watch_seat;
            if (ws < 0 || ws >= matched_rm->lm->match.num_players) ws = matched_seat;
            ShBattle *sb = (matched_rm->lm->phase == SH_PHASE_UNITE)
                               ? matched_rm->lm->unite_battle
                               : (matched_rm->lm->battles[ws]
                                      ? matched_rm->lm->battles[ws]
                                      : (matched_rm->lm->seat_boss_partner[ws] >= 0 ? matched_rm->lm->battles[matched_rm->lm->seat_boss_partner[ws]] : NULL));
            if (ws >= 0 && ws < matched_rm->lm->match.num_players && sb) {
                size_t flen = sh_live_match_emit_field_json(matched_rm->lm, ws, srv->json_tmp, srv->json_tmp_cap);
                if (flen >= srv->json_tmp_cap && json_tmp_ensure(srv, flen + 1u)) {
                    flen = sh_live_match_emit_field_json(matched_rm->lm, ws, srv->json_tmp, srv->json_tmp_cap);
                }
                if (flen > 0u && flen < srv->json_tmp_cap) {
                    (void)sh_server_send_text(srv, c->conn_id, srv->json_tmp, flen, false);
                }
                /* Emit immediate b.snap so paused solo matches / F5 reconnects render unit positions right away */
                char fid[64];
                if (matched_rm->lm->phase == SH_PHASE_UNITE) snprintf(fid, sizeof(fid), "u");
                else if ((matched_rm->lm->phase == SH_PHASE_FINAL_ASSAULT || matched_rm->lm->phase == SH_PHASE_HIDDEN_CORE) &&
                         matched_rm->lm->seat_boss_pair_idx[ws] >= 0) {
                    snprintf(fid, sizeof(fid), "b%d", (int)(matched_rm->lm->seat_boss_pair_idx[ws] + 1));
                } else {
                    snprintf(fid, sizeof(fid), "n:%s", matched_rm->lm->player_ids[ws]);
                }
                size_t slen = sh_wire_emit_snap(sb, fid, srv->json_tmp, srv->json_tmp_cap);
                if (slen >= srv->json_tmp_cap && json_tmp_ensure(srv, slen + 1u)) {
                    slen = sh_wire_emit_snap(sb, fid, srv->json_tmp, srv->json_tmp_cap);
                }
                if (slen > 0u && slen < srv->json_tmp_cap) {
                    (void)sh_server_send_text(srv, c->conn_id, srv->json_tmp, slen, false);
                }
            }
        } else if (matched_rm->lm->phase == SH_PHASE_PREP) {
            int32_t ws = matched_rm->lm->seats[matched_seat].watch_seat;
            if (ws >= 0 && ws < matched_rm->lm->match.num_players && ws != matched_seat) {
                size_t flen = sh_live_match_emit_prep_field_json(matched_rm->lm, ws, srv->json_tmp, srv->json_tmp_cap);
                if (flen >= srv->json_tmp_cap && json_tmp_ensure(srv, flen + 1u)) {
                    flen = sh_live_match_emit_prep_field_json(matched_rm->lm, ws, srv->json_tmp, srv->json_tmp_cap);
                }
                if (flen > 0u && flen < srv->json_tmp_cap) {
                    (void)sh_server_send_text(srv, c->conn_id, srv->json_tmp, flen, false);
                }
            }
        } else if (matched_rm->lm->phase == SH_PHASE_RESULT || matched_rm->lm->phase == SH_PHASE_ENDED) {
            size_t rlen = sh_live_match_emit_result_json(matched_rm->lm, srv->json_tmp, srv->json_tmp_cap);
            if (rlen >= srv->json_tmp_cap && json_tmp_ensure(srv, rlen + 1u)) {
                rlen = sh_live_match_emit_result_json(matched_rm->lm, srv->json_tmp, srv->json_tmp_cap);
            }
            if (rlen > 0u && rlen < srv->json_tmp_cap) {
                (void)sh_server_send_text(srv, c->conn_id, srv->json_tmp, rlen, false);
            }
        }
        return;
    }

    /* ---- hello -> welcome + immediate presence.state ---- */
    if (type_eq(&insp, "hello")) {
        if (srv->has_online_limit) {
            srv_sync_maintenance(srv, now_ms, false);
        }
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
        int64_t sd_num = 0;
        if (js_get_bool(payload, payload_len, "stateDelta", &want_delta) ||
            js_get_bool(payload, payload_len, "delta", &want_delta)) {
            /* boolean opt-in */
        } else if (js_get_i64(payload, payload_len, "stateDelta", &sd_num) ||
                   js_get_i64(payload, payload_len, "delta", &sd_num)) {
            want_delta = (sd_num >= 1);
        }

        /* Owner key verification (SP_OWNER_FILE): string <= 128 chars; bool false/ignored if absent */
        const uint8_t *ow_v = NULL; size_t ow_l = 0u;
        if (js_find_field(payload, payload_len, "owner", &ow_v, &ow_l)) {
            if (ow_l >= 2u && ow_v[0] == '"') {
                char owner_key[136] = "";
                if (!js_unescape_string(ow_v, ow_l, owner_key, sizeof(owner_key)) || strlen(owner_key) > 128u) {
                    send_err_json(srv, idx, "BAD_MSG", "bad field owner", &insp);
                    return;
                }
                owner = srv_owner_verify(srv, owner_key);
            } else if ((ow_l == 4u && memcmp(ow_v, "true", 4u) == 0) ||
                       (ow_l == 5u && memcmp(ow_v, "false", 5u) == 0)) {
                owner = (!srv->has_owner_file && ow_l == 4u);
            } else if (!(ow_l == 4u && memcmp(ow_v, "null", 4u) == 0)) {
                send_err_json(srv, idx, "BAD_MSG", "bad field owner", &insp);
                return;
            }
        }
        if (!owner && srv_owner_is_reserved(srv, name)) {
            send_err_json(srv, idx, "NAME_REJECTED", "reserved", &insp);
            return;
        }

        bool no_replace = false;
        (void)js_get_bool(payload, payload_len, "noReplace", &no_replace);
        int64_t claim_at = 0;
        bool has_claim_at = js_get_i64(payload, payload_len, "claimAt", &claim_at);

        if (want_delta) {
            (void)sh_delta_socket_enable(srv->delta, c->conn_id, true);
        }

        int32_t sidx = c->session_idx;
        bool repeat_hello = (sidx >= 0);
        bool resumed = false;
        bool had_unknown_token = false;
        char cap_ver[32];
        cap_ver[0] = '\0';
        (void)js_get_string(payload, payload_len, "playerCapacityVersion", cap_ver, sizeof(cap_ver));
        bool has_cap_ver = (strcmp(cap_ver, "capacity-3") == 0);
        char req_tok[64];
        req_tok[0] = '\0';
        (void)js_get_string(payload, payload_len, "token", req_tok, sizeof(req_tok));
        if (sidx < 0 && req_tok[0] != '\0' && srv->session_tokens) {
            for (uint32_t si = 0u; si < srv->session_map_cap; si++) {
                if (srv->session_tokens[si][0] == '\0') continue;
                if (strcmp(srv->session_tokens[si], req_tok) != 0) continue;
                const ShSession *cand = sh_lobby_get_session(srv->lobby, (int32_t)si);
                if (!cand || !cand->active) {
                    srv->session_tokens[si][0] = '\0';
                    continue;
                }
                int32_t old_cidx = srv->session_to_conn[si];
                bool live_elsewhere = (cand->connected && old_cidx >= 0 && old_cidx != idx &&
                                       (uint32_t)old_cidx < srv->max_conns &&
                                       srv->conns[old_cidx].active &&
                                       srv->conns[old_cidx].session_idx == (int32_t)si);
                if (live_elsewhere &&
                    (no_replace || (has_claim_at && cand->has_claim_at && claim_at > cand->claim_at_ms))) {
                    srv->hello_in_use++;
                    send_err_json(srv, idx, "SESSION_IN_USE", "session already connected", &insp);
                    return;
                }
                if (cand->room_idx >= 0) {
                    const ShRoom *cr = sh_lobby_get_room(srv->lobby, cand->room_idx);
                    if (cr && cr->capacity > SH_LOBBY_DEFAULT_CAPACITY && !has_cap_ver) {
                        send_err_json(srv, idx, "BAD_MSG", "playerCapacityVersion required", &insp);
                        return;
                    }
                }
                if (old_cidx >= 0 && old_cidx != idx && (uint32_t)old_cidx < srv->max_conns &&
                    srv->conns[old_cidx].active && srv->conns[old_cidx].session_idx == (int32_t)si) {
                    srv->conns[old_cidx].session_idx = -1;
                    srv->conns[old_cidx].session_id = 0u;
                    conn_send_ws_close(srv, old_cidx, 4001u, "replaced");
                    conn_close(srv, old_cidx);
                }
                sidx = (int32_t)si;
                c->session_idx = sidx;
                c->session_id = cand->session_id;
                srv->session_to_conn[sidx] = idx;
                (void)sh_lobby_register_session(srv->lobby, cand->player_id, name, c->addr_hash, owner, now_ms, NULL);
                (void)sh_lobby_set_supports_capacity(srv->lobby, sidx, has_cap_ver);
                if (cand->room_idx >= 0 && (uint32_t)cand->room_idx < srv->room_match_cap &&
                    srv->room_matches[cand->room_idx].lm) {
                    ShRoomMatch *rm = &srv->room_matches[cand->room_idx];
                    for (int32_t ms = 0; ms < rm->seat_count; ms++) {
                        if (rm->seat_sessions[ms] == sidx) {
                            sh_live_match_bind_socket(rm->lm, ms, c->conn_id);
                            break;
                        }
                    }
                }
                resumed = true;
                break;
            }
            if (!resumed) had_unknown_token = true;
        }
        if (sidx < 0) {
            if (srv->has_online_limit && srv->online_limit.values.limit > 0 &&
                sh_lobby_online_count(srv->lobby) >= (uint32_t)srv->online_limit.values.limit) {
                char fdet[96];
                snprintf(fdet, sizeof(fdet), "online=%u limit=%u retry=20",
                         (unsigned)sh_lobby_online_count(srv->lobby),
                         (unsigned)srv->online_limit.values.limit);
                send_err_json(srv, idx, "SERVER_FULL", fdet, &insp);
                return;
            }
            ShLobbyErr err = SH_LOBBY_OK;
            sidx = sh_lobby_register_session(srv->lobby, pid, name, c->addr_hash, owner, now_ms, &err);
            if (sidx < 0) {
                send_err_json(srv, idx, lobby_err_code(err), "session registration failed", &insp);
                return;
            }
            if (!session_map_ensure(srv, sidx)) {
                sh_lobby_unregister_session(srv->lobby, sidx, now_ms);
                send_err_json(srv, idx, "INTERNAL", "session map oom", &insp);
                return;
            }
            const ShSession *s = sh_lobby_get_session(srv->lobby, sidx);
            c->session_idx = sidx;
            c->session_id = s ? s->session_id : 0u;
            srv->session_to_conn[sidx] = idx;
            (void)sh_lobby_set_supports_capacity(srv->lobby, sidx, has_cap_ver);
            if (had_unknown_token) srv->hello_unknown_token++;
            else srv->hello_fresh++;
        } else if (resumed) {
            srv->hello_resumed++;
        } else if (repeat_hello) {
            const ShSession *prev_s = sh_lobby_get_session(srv->lobby, sidx);
            if (prev_s) {
                (void)sh_lobby_register_session(srv->lobby, prev_s->player_id, name, c->addr_hash, owner, now_ms, NULL);
            }
            (void)sh_lobby_set_supports_capacity(srv->lobby, sidx, has_cap_ver);
        }
        {
            ShSession *ms = (ShSession *)sh_lobby_get_session(srv->lobby, sidx);
            if (ms && has_claim_at) {
                ms->claim_at_ms = claim_at;
                ms->has_claim_at = 1u;
            }
        }

        const ShSession *s = sh_lobby_get_session(srv->lobby, sidx);
        char esc_pid[SH_PLAYER_ID_MAX * 2];
        char esc_name[SH_PLAYER_NAME_MAX * 2];
        json_escape_str(esc_pid, sizeof(esc_pid), s ? s->player_id : pid);
        json_escape_str(esc_name, sizeof(esc_name), s ? s->name : name);

        char tok[36];
        if ((resumed || repeat_hello) && (uint32_t)sidx < srv->session_map_cap && srv->session_tokens[sidx][0] != '\0') {
            snprintf(tok, sizeof(tok), "%s", srv->session_tokens[sidx]);
        } else {
            uint64_t tok_hi = srv_hash_u32(c->session_id ^ (uint32_t)now_ms) ^
                              ((uint64_t)c->conn_id * UINT64_C(0x9E3779B97F4A7C15));
            uint64_t tok_lo = srv_hash_u32((uint32_t)((uint64_t)now_ms >> 16) ^ (uint32_t)(++srv->auto_pid_seq)) ^
                              c->addr_hash;
            snprintf(tok, sizeof(tok), "%016llx%016llx",
                     (unsigned long long)tok_hi, (unsigned long long)tok_lo);
            if (session_map_ensure(srv, sidx)) {
                snprintf(srv->session_tokens[sidx], sizeof(srv->session_tokens[sidx]), "%s", tok);
            }
        }

        const char *kitted = srv->diy_kitted_json ? srv->diy_kitted_json : "[]";
        size_t need = srv->diy_kitted_len + 1024u;
        if (json_tmp_ensure(srv, need)) {
            int n = 0;
            const char *owner_frag = (s && s->owner) ? ",\"owner\":true" : "";
            char spec_frag[32];
            spec_frag[0] = '\0';
            uint32_t max_spec = sh_lobby_max_spectators(srv->lobby);
            if (max_spec > 0u && max_spec != SH_LOBBY_DEFAULT_MAX_SPECTATORS) {
                snprintf(spec_frag, sizeof(spec_frag), ",\"maxSpectators\":%u", (unsigned)max_spec);
            }
            const char *res_str = resumed ? "true" : "false";
            const char *van_cs = srv->versions ? sh_versions_vanilla_cs(srv->versions) : SH_LOBBY_VANILLA_CS;
            char ver_frag[2048];
            ver_frag[0] = '\0';
            if (srv->versions && sh_versions_has_non_default(srv->versions)) {
                char varr[1920];
                int32_t vn = sh_versions_emit_welcome_array(srv->versions, varr, sizeof(varr));
                if (vn > 0) {
                    snprintf(ver_frag, sizeof(ver_frag), ",\"versions\":%s", varr);
                }
            }
            if (insp.has_rid && insp.rid_raw_len > 0u && insp.rid_raw_len < 64u) {
                n = snprintf(
                    srv->json_tmp, srv->json_tmp_cap,
                    "{\"t\":\"welcome\",\"playerId\":\"%s\",\"token\":\"%s\","
                    "\"name\":\"%s\",\"serverNow\":%lld,\"version\":1,\"resumed\":%s%s%s,"
                    "\"diyKitted\":%s,"
                    "\"content\":{\"vanilla\":\"%s\"}%s,"
                    "\"queueRules\":[\"standard\",\"experimental\",\"custom\"],"
                    "\"rid\":%.*s}",
                    esc_pid, tok, esc_name, (long long)now_ms, res_str, owner_frag, spec_frag, kitted,
                    van_cs, ver_frag,
                    (int)insp.rid_raw_len, (const char *)insp.rid_raw_ptr);
            } else {
                n = snprintf(
                    srv->json_tmp, srv->json_tmp_cap,
                    "{\"t\":\"welcome\",\"playerId\":\"%s\",\"token\":\"%s\","
                    "\"name\":\"%s\",\"serverNow\":%lld,\"version\":1,\"resumed\":%s%s%s,"
                    "\"diyKitted\":%s,"
                    "\"content\":{\"vanilla\":\"%s\"}%s,"
                    "\"queueRules\":[\"standard\",\"experimental\",\"custom\"]}",
                    esc_pid, tok, esc_name, (long long)now_ms, res_str, owner_frag, spec_frag, kitted,
                    van_cs, ver_frag);
            }
            if (n > 0 && (size_t)n < srv->json_tmp_cap) {
                (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT,
                                         (const uint8_t *)srv->json_tmp, (size_t)n, false);
            }
        }

        /* Deliver deferred room.closed { reason: "kicked" } when an offline-kicked player reconnects */
        if (resumed && sidx >= 0 && (uint32_t)sidx < srv->session_map_cap &&
            srv->session_kicked && srv->session_kicked[sidx]) {
            srv->session_kicked[sidx] = 0u;
            static const char kclosed[] = "{\"t\":\"room.closed\",\"reason\":\"kicked\"}";
            (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT,
                                     (const uint8_t *)kclosed, sizeof(kclosed) - 1u, false);
        }

        /* Immediately emit id.token (if socket has signed identity) & initial presence.state */
        if (c->has_identity && c->identity_tok[0] != '\0') {
            char idmsg[SH_IDENTITY_MAX_LEN + 64u];
            int idn = c->identity_fresh
                ? snprintf(idmsg, sizeof(idmsg), "{\"t\":\"id.token\",\"token\":\"%s\",\"fresh\":true}", c->identity_tok)
                : snprintf(idmsg, sizeof(idmsg), "{\"t\":\"id.token\",\"token\":\"%s\"}", c->identity_tok);
            if (idn > 0 && (size_t)idn < sizeof(idmsg)) {
                (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)idmsg, (size_t)idn, false);
            }
        }
        char pbuf[256];
        int32_t plen = sh_lobby_emit_presence_json(
            srv->lobby, sh_lobby_presence_seq(srv->lobby) + srv->maint_presence_seq, now_ms, pbuf, sizeof(pbuf));
        if (plen > 0) {
            (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)pbuf, (size_t)plen, false);
        }
        /* Push current matchmaking queue.state on every hello (idle or queued) */
        srv_send_queue_state_for_session(srv, idx, c->session_id);

        if (s && s->room_idx >= 0) {
            int32_t room_idx = s->room_idx;
            broadcast_room_state(srv, room_idx, now_ms);
            if ((uint32_t)room_idx < srv->room_match_cap &&
                srv->room_matches[room_idx].remote_match) {
                ShRoomMatch *rm = &srv->room_matches[room_idx];
                int32_t seat = room_match_find_seat(rm, c->session_idx);
                if (seat >= 0) {
                    srv_coord_reissue_and_send_bind(srv, idx, rm, seat, c->session_idx, now_ms);
                } else if (s->is_spectator) {
                    srv_coord_send_spectator_bind(srv, idx, rm, now_ms);
                }
            } else if ((uint32_t)room_idx < srv->room_match_cap && srv->room_matches[room_idx].lm) {
                ShRoomMatch *rm = &srv->room_matches[room_idx];
                ShLiveMatch *lm = rm->lm;
                sh_delta_socket_reset(srv->delta, c->conn_id);
                size_t len = sh_live_match_emit_public_json(lm, now_ms, srv->json_tmp, srv->json_tmp_cap);
                if (len >= srv->json_tmp_cap && json_tmp_ensure(srv, len + 1u)) {
                    len = sh_live_match_emit_public_json(lm, now_ms, srv->json_tmp, srv->json_tmp_cap);
                }
                if (len > 0u && len < srv->json_tmp_cap) {
                    (void)sh_server_send_text(srv, c->conn_id, srv->json_tmp, len, false);
                }
                int32_t seat = room_match_find_seat(rm, c->session_idx);
                if (seat >= 0 && seat < lm->match.num_players) {
                    sh_live_match_set_connected(lm, seat, true, false, now_ms);
                    len = sh_live_match_emit_private_json(lm, seat, srv->json_tmp, srv->json_tmp_cap);
                    if (len >= srv->json_tmp_cap && json_tmp_ensure(srv, len + 1u)) {
                        len = sh_live_match_emit_private_json(lm, seat, srv->json_tmp, srv->json_tmp_cap);
                    }
                    if (len > 0u && len < srv->json_tmp_cap) {
                        (void)sh_server_send_text(srv, c->conn_id, srv->json_tmp, len, false);
                    }
                }
                if (sh_phase_is_combat(lm->phase)) {
                    int32_t ws = (seat >= 0 && seat < lm->match.num_players)
                                     ? lm->seats[seat].watch_seat
                                     : rm_spec_get_watch_seat(rm, c->session_idx);
                    if (seat >= 0 && (lm->match.players[seat].eliminated || lm->seats[seat].left)) {
                        int32_t fs = sh_live_match_resolve_follow_seat(lm, lm->seats[seat].watch_pref_seat, seat);
                        if (fs >= 0) { lm->seats[seat].watch_seat = fs; ws = fs; }
                    }
                    srv_send_watch_snapshot(srv, c->conn_id, lm, ws, lm->phase == SH_PHASE_UNITE, false);
                } else if (lm->phase == SH_PHASE_PREP || lm->phase == SH_PHASE_SP_DRAFT || lm->phase == SH_PHASE_ROUND_START) {
                    bool is_follower = (seat < 0) || (seat >= 0 && (lm->match.players[seat].eliminated || lm->seats[seat].left));
                    if (is_follower) {
                        int32_t ws = (seat >= 0)
                                         ? sh_live_match_resolve_follow_seat(lm, lm->seats[seat].watch_pref_seat, seat)
                                         : rm_spec_get_watch_seat(rm, c->session_idx);
                        if (seat >= 0 && ws >= 0) lm->seats[seat].watch_seat = ws;
                        srv_send_watch_snapshot(srv, c->conn_id, lm, ws, false, true);
                    } else if (lm->seats[seat].watch_seat >= 0 && lm->seats[seat].watch_seat != seat) {
                        srv_send_watch_snapshot(srv, c->conn_id, lm, lm->seats[seat].watch_seat, false, true);
                    }
                }
            } else if (resumed) {
                srv_send_result_replay(srv, idx, room_idx, s);
            }
        }
        return;
    }

    /* ---- Auto-sent browser boot & profile messages ---- */
    if (insp.is_heavy &&
        !type_eq(&insp, "room.loadout") && !type_eq(&insp, "room.ownership") &&
        !type_eq(&insp, "room.diy") && !type_eq(&insp, "room.skins") &&
        !type_eq(&insp, "room.card")) {
        if (!conn_rl_take_heavy(srv, c, now_ms)) {
            srv->stats.rate_drops++;
            send_err_json(srv, idx, "RATE", "rate limited", &insp);
            return;
        }
    }
    if (type_eq(&insp, "rc.verify")) {
        const uint8_t *rc_val = NULL;
        size_t rc_vlen = 0u;
        if (js_find_field(payload, payload_len, "receipt", &rc_val, &rc_vlen)) {
            char rc_str[SH_RECEIPT_MAX_LEN + 16u];
            if (!js_unescape_string(rc_val, rc_vlen, rc_str, sizeof(rc_str))) {
                send_err_json(srv, idx, "BAD_MSG", "invalid receipt field", &insp);
                return;
            }
            bool ok = sh_receipt_verify(&srv->rc_ring, rc_str, strlen(rc_str), now_ms, NULL);
            char resp[192];
            int n = (insp.has_rid && insp.rid_raw_len > 0u && insp.rid_raw_len < 64u)
                        ? snprintf(resp, sizeof(resp), "{\"t\":\"ok\",\"rid\":%.*s,\"valid\":%s}",
                                   (int)insp.rid_raw_len, (const char *)insp.rid_raw_ptr,
                                   ok ? "true" : "false")
                        : snprintf(resp, sizeof(resp), "{\"t\":\"ok\",\"valid\":%s}",
                                   ok ? "true" : "false");
            if (n > 0 && (size_t)n < sizeof(resp)) {
                (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)resp, (size_t)n, false);
            }
            return;
        }
        const uint8_t *codes_v = NULL;
        size_t codes_len = 0u;
        if ((js_find_field(payload, payload_len, "codes", &codes_v, &codes_len) ||
             js_find_field(payload, payload_len, "rc", &codes_v, &codes_len)) &&
            codes_len >= 2u && codes_v[0] == '[') {
            char out[8192];
            size_t pos = 0u;
            int n = (insp.has_rid && insp.rid_raw_len > 0u && insp.rid_raw_len < 64u)
                        ? snprintf(out, sizeof(out), "{\"t\":\"ok\",\"rid\":%.*s,\"valid\":[",
                                   (int)insp.rid_raw_len, (const char *)insp.rid_raw_ptr)
                        : snprintf(out, sizeof(out), "{\"t\":\"ok\",\"valid\":[");
            if (n <= 0 || (size_t)n >= sizeof(out)) return;
            pos = (size_t)n;

            bool first = true;
            size_t p = js_skip_ws(codes_v, codes_len, 1u);
            while (p < codes_len && codes_v[p] != ']') {
                size_t ve = js_skip_value(codes_v, codes_len, p);
                if (ve == SIZE_MAX) break;
                char item[SH_RECEIPT_MAX_LEN + 16u];
                int ok_v = 0;
                if (js_unescape_string(codes_v + p, ve - p, item, sizeof(item))) {
                    size_t ilen = strlen(item);
                    if (sh_receipt_verify(&srv->rc_ring, item, ilen, now_ms, NULL)) {
                        ok_v = 1;
                    }
                }
                int an = snprintf(out + pos, sizeof(out) - pos, "%s%d", first ? "" : ",", ok_v);
                if (an > 0 && pos + (size_t)an + 4u < sizeof(out)) {
                    pos += (size_t)an;
                    first = false;
                }
                p = js_skip_ws(codes_v, codes_len, ve);
                if (p < codes_len && codes_v[p] == ',') p = js_skip_ws(codes_v, codes_len, p + 1u);
            }
            if (pos + 2u < sizeof(out)) {
                out[pos++] = ']';
                out[pos++] = '}';
                (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)out, pos, false);
            }
            return;
        }
        send_err_json(srv, idx, "BAD_MSG", "missing receipt", &insp);
        return;
    }
    if (type_eq(&insp, "room.contentReady")) {
        if (c->session_idx >= 0) {
            char cs_s[96] = "";
            bool ok_v = true;
            (void)js_get_string(payload, payload_len, "cs", cs_s, sizeof(cs_s));
            (void)js_get_bool(payload, payload_len, "ok", &ok_v);
            (void)sh_lobby_set_content_ready(srv->lobby, c->session_idx, cs_s, ok_v);
            const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
            if (s && s->room_idx >= 0) {
                broadcast_room_state(srv, s->room_idx, now_ms);
            }
        }
        send_ok_json(srv, idx, 0u, &insp);
        return;
    }
    if (type_eq(&insp, "plugins.preview")) {
        char resp[256];
        int n = (insp.has_rid && insp.rid_raw_len > 0u && insp.rid_raw_len < 64u)
                    ? snprintf(resp, sizeof(resp),
                               "{\"t\":\"ok\",\"rid\":%.*s,\"plugins\":[],\"policy\":{}}",
                               (int)insp.rid_raw_len, (const char *)insp.rid_raw_ptr)
                    : snprintf(resp, sizeof(resp), "{\"t\":\"ok\",\"plugins\":[],\"policy\":{}}");
        if (n > 0 && (size_t)n < sizeof(resp)) {
            (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)resp, (size_t)n, false);
        }
        return;
    }
    if (type_eq(&insp, "p2p.enable")) {
        static const char cfg_msg[] = "{\"t\":\"p2p.config\",\"enabled\":false}";
        (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)cfg_msg, sizeof(cfg_msg) - 1u, false);
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.list (answers on its ok with rooms array) ---- */
    if (type_eq(&insp, "room.list")) {
        int32_t raw_len = sh_lobby_emit_room_list_json(
            srv->lobby, srv->json_tmp + 64u, srv->json_tmp_cap - 128u);
        if (raw_len < 2 || srv->json_tmp[64u] != '{') {
            send_err_json(srv, idx, "INTERNAL", "room list encode failed", &insp);
            return;
        }
        /* Splice "t":"ok", right after opening '{' (plus optional rid) */
        char prefix[128];
        int plen = 0;
        if (insp.has_rid && insp.rid_raw_len < 64u) {
            plen = snprintf(prefix, sizeof(prefix), "{\"t\":\"ok\",\"rid\":%.*s,",
                            (int)insp.rid_raw_len, (const char *)insp.rid_raw_ptr);
        } else {
            plen = snprintf(prefix, sizeof(prefix), "{\"t\":\"ok\",");
        }
        if (plen <= 0 || (size_t)plen > 64u) {
            send_err_json(srv, idx, "INTERNAL", "room list header overflow", &insp);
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
        send_err_json(srv, idx, "BAD_MSG", "send hello first", &insp);
        return;
    }

    /* ---- room.elo ---- */
    if (type_eq(&insp, "room.elo")) {
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (s && s->room_idx >= 0 && !s->is_spectator) {
            const ShRoom *r = sh_lobby_get_room(srv->lobby, s->room_idx);
            if (r && r->in_match) {
                send_err_json(srv, idx, "ROOM_STARTED", "stored for the next match", &insp);
                return;
            }
        }
        send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.trophies / room.consent ---- */
    if (type_eq(&insp, "room.trophies") || type_eq(&insp, "room.consent")) {
        send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.loadout ---- */
    if (type_eq(&insp, "room.loadout")) {
        bool nook = false;
        if (srv->cfg.role == SH_ROLE_COORDINATOR) (void)js_get_bool(payload, payload_len, "_nook", &nook);
        const uint8_t *ev = NULL; size_t el = 0u;
        if (!js_find_field(payload, payload_len, "entries", &ev, &el)) {
            if (!nook) send_err_json(srv, idx, "BAD_MSG", "entries must be an object", &insp);
            return;
        }
        const uint8_t *opsv = NULL; size_t opsl = 0u;
        (void)js_find_field(payload, payload_len, "ops", &opsv, &opsl);
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        const ShRoom *r = (s && s->room_idx >= 0) ? sh_lobby_get_room(srv->lobby, s->room_idx) : NULL;
        const ShSettingsCatalog *cat = srv_settings_cat_for(srv, r);
        char *lo_json = NULL, *ops_json = NULL;
        char ecode[24] = "BAD_MSG", edet[128] = "";
        if (!sh_settings_check_loadout(cat, ev, el, opsv, opsl, &lo_json, &ops_json,
                                       ecode, sizeof(ecode), edet, sizeof(edet))) {
            if (!nook) {
                if (strcmp(ecode, "BAD_MSG") != 0 && !conn_rl_take_heavy(srv, c, now_ms)) {
                    srv->stats.rate_drops++;
                    send_err_json(srv, idx, "RATE", "room.loadout too often", &insp);
                    return;
                }
                send_err_json(srv, idx, ecode, edet[0] ? edet : "invalid loadout", &insp);
            }
            return;
        }
        if (!nook && !conn_rl_take_heavy(srv, c, now_ms)) {
            free(lo_json); free(ops_json);
            srv->stats.rate_drops++;
            send_err_json(srv, idx, "RATE", "room.loadout too often", &insp);
            return;
        }
        const char *cs = (srv->versions && r) ? sh_versions_cs_of(srv->versions, r->version_str)
                       : (srv->versions ? sh_versions_cs_of(srv->versions, sh_versions_default_id(srv->versions)) : SH_LOBBY_VANILLA_CS);
        (void)sh_lobby_set_loadout(srv->lobby, c->session_idx, lo_json, ops_json, cs);
        if (nook) {
            free(lo_json); free(ops_json);
            return;
        }
        if (s && s->room_idx >= 0 && !s->is_spectator && r && r->in_match &&
            (uint32_t)s->room_idx < srv->room_match_cap && srv->room_matches[s->room_idx].lm) {
            ShRoomMatch *rm = &srv->room_matches[s->room_idx];
            int32_t mseat = room_match_find_seat(rm, c->session_idx);
            if (mseat >= 0) {
                ShLiveErr lerr = sh_live_match_set_seat_loadout(rm->lm, mseat, lo_json, ops_json);
                free(lo_json); free(ops_json);
                if (lerr != SH_LIVE_OK) {
                    send_err_json(srv, idx, "WRONG_PHASE", "loadout locked after briefing", &insp);
                    return;
                }
                flush_match_dirty(srv, rm, now_ms);
                send_ok_json(srv, idx, 0u, &insp);
                return;
            }
        }
        free(lo_json); free(ops_json);
        send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.ownership ---- */
    if (type_eq(&insp, "room.ownership")) {
        const uint8_t *nv = NULL; size_t nl = 0u;
        if (!js_find_field(payload, payload_len, "notOwned", &nv, &nl)) {
            send_err_json(srv, idx, "BAD_MSG", "notOwned must be an array", &insp);
            return;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        const ShRoom *r = (s && s->room_idx >= 0) ? sh_lobby_get_room(srv->lobby, s->room_idx) : NULL;
        const ShSettingsCatalog *cat = srv_settings_cat_for(srv, r);
        char *out_json = NULL;
        char ecode[24] = "BAD_MSG";
        if (!sh_settings_check_ownership(cat, nv, nl, &out_json, ecode, sizeof(ecode))) {
            send_err_json(srv, idx, ecode, "invalid notOwned", &insp);
            return;
        }
        if (!conn_rl_take_heavy(srv, c, now_ms)) {
            free(out_json);
            srv->stats.rate_drops++;
            send_err_json(srv, idx, "RATE", "room.ownership too often", &insp);
            return;
        }
        const char *cs = (srv->versions && r) ? sh_versions_cs_of(srv->versions, r->version_str)
                       : (srv->versions ? sh_versions_cs_of(srv->versions, sh_versions_default_id(srv->versions)) : SH_LOBBY_VANILLA_CS);
        (void)sh_lobby_set_ownership(srv->lobby, c->session_idx, out_json, cs);
        free(out_json);
        if (s && s->room_idx >= 0 && !s->is_spectator && r && r->in_match) {
            send_err_json(srv, idx, "ROOM_STARTED", "stored for the next match", &insp);
            return;
        }
        send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.diy ---- */
    if (type_eq(&insp, "room.diy")) {
        const uint8_t *pv = NULL; size_t pl = 0u;
        if (!js_find_field(payload, payload_len, "picks", &pv, &pl)) {
            send_err_json(srv, idx, "BAD_MSG", "picks must be an object", &insp);
            return;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        const ShRoom *r = (s && s->room_idx >= 0) ? sh_lobby_get_room(srv->lobby, s->room_idx) : NULL;
        const ShSettingsCatalog *cat = srv_settings_cat_for(srv, r);
        bool collab_on = (r && (r->exp_flags & SH_EXP_COLLAB_OPS) != 0u);
        char *out_json = NULL;
        char ecode[24] = "BAD_MSG";
        if (!sh_settings_check_diy(cat, pv, pl, srv_is_kitted_cb, srv, collab_on,
                                   &out_json, ecode, sizeof(ecode))) {
            send_err_json(srv, idx, ecode, "invalid diy picks", &insp);
            return;
        }
        if (!conn_rl_take_heavy(srv, c, now_ms)) {
            free(out_json);
            srv->stats.rate_drops++;
            send_err_json(srv, idx, "RATE", "room.diy too often", &insp);
            return;
        }
        const char *cs = (srv->versions && r) ? sh_versions_cs_of(srv->versions, r->version_str)
                       : (srv->versions ? sh_versions_cs_of(srv->versions, sh_versions_default_id(srv->versions)) : SH_LOBBY_VANILLA_CS);
        (void)sh_lobby_set_diy(srv->lobby, c->session_idx, out_json, cs);
        free(out_json);
        if (s && s->room_idx >= 0 && !s->is_spectator && r && r->in_match) {
            send_err_json(srv, idx, "ROOM_STARTED", "stored for the next match", &insp);
            return;
        }
        send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.skins ---- */
    if (type_eq(&insp, "room.skins")) {
        bool nook = false;
        if (srv->cfg.role == SH_ROLE_COORDINATOR) (void)js_get_bool(payload, payload_len, "_nook", &nook);
        const uint8_t *cv = NULL; size_t cl = 0u;
        if (!js_find_field(payload, payload_len, "choices", &cv, &cl)) {
            if (!nook) send_err_json(srv, idx, "BAD_MSG", "choices must be an object", &insp);
            return;
        }
        char *out_json = NULL;
        char ecode[24] = "BAD_MSG";
        if (!sh_settings_check_skins(cv, cl, &out_json, ecode, sizeof(ecode))) {
            if (!nook) send_err_json(srv, idx, ecode, "invalid skin choices", &insp);
            return;
        }
        if (!nook && !conn_rl_take_heavy(srv, c, now_ms)) {
            free(out_json);
            srv->stats.rate_drops++;
            send_err_json(srv, idx, "RATE", "room.skins too often", &insp);
            return;
        }
        (void)sh_lobby_set_skins(srv->lobby, c->session_idx, out_json);
        if (nook) {
            free(out_json);
            return;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        const ShRoom *r = (s && s->room_idx >= 0) ? sh_lobby_get_room(srv->lobby, s->room_idx) : NULL;
        if (s && s->room_idx >= 0 && !s->is_spectator && r && r->in_match &&
            (uint32_t)s->room_idx < srv->room_match_cap && srv->room_matches[s->room_idx].lm) {
            ShRoomMatch *rm = &srv->room_matches[s->room_idx];
            int32_t mseat = room_match_find_seat(rm, c->session_idx);
            if (mseat >= 0) {
                ShLiveErr lerr = sh_live_match_set_seat_skins(rm->lm, mseat, out_json);
                free(out_json);
                if (lerr != SH_LIVE_OK) {
                    send_err_json(srv, idx, "WRONG_PHASE", "skins locked after briefing", &insp);
                    return;
                }
                flush_match_dirty(srv, rm, now_ms);
                send_ok_json(srv, idx, 0u, &insp);
                return;
            }
        }
        free(out_json);
        send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.card ---- */
    if (type_eq(&insp, "room.card")) {
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (!s) { send_err_json(srv, idx, "INTERNAL", "missing session", &insp); return; }
        const ShRoom *cr = (s->room_idx >= 0) ? sh_lobby_get_room(srv->lobby, s->room_idx) : NULL;
        const ShSettingsCatalog *cat = srv_settings_cat_for(srv, cr);
        ShCard next = s->card;
        const uint8_t *fv = NULL; size_t fl = 0u;
        bool has_char_field = js_find_field(payload, payload_len, "charId", &fv, &fl);
        bool has_look_field = false;
        if (has_char_field) {
            char tmp[48];
            if (fl < 2u || fv[0] != '"' || !js_unescape_string(fv, fl, tmp, sizeof(tmp))) {
                send_err_json(srv, idx, "BAD_MSG", "invalid charId", &insp);
                return;
            }
            if (tmp[0] != '\0' && !sh_settings_card_char_allowed(cat, tmp)) {
                send_err_json(srv, idx, "BAD_MSG", "unknown operator", &insp);
                return;
            }
            if (strcmp(next.char_id, tmp) != 0) {
                next.look[0] = '\0';
                next.art_x = -1; next.art_y = -1; next.art_zoom = -1;
            }
            snprintf(next.char_id, sizeof(next.char_id), "%s", tmp);
        }
        if (js_find_field(payload, payload_len, "avatar", &fv, &fl)) {
            char tmp[48];
            if (fl < 2u || fv[0] != '"' || !js_unescape_string(fv, fl, tmp, sizeof(tmp))) {
                send_err_json(srv, idx, "BAD_MSG", "invalid avatar", &insp);
                return;
            }
            if (tmp[0] != '\0' && !sh_settings_card_avatar_allowed(cat, tmp)) {
                send_err_json(srv, idx, "BAD_MSG", "unknown operator", &insp);
                return;
            }
            if (strcmp(next.avatar, tmp) != 0) next.avatar_look[0] = '\0';
            snprintf(next.avatar, sizeof(next.avatar), "%s", tmp);
        }
        if (js_find_field(payload, payload_len, "look", &fv, &fl)) {
            char tmp[64];
            if (fl < 2u || fv[0] != '"' || !js_unescape_string(fv, fl, tmp, sizeof(tmp))) {
                send_err_json(srv, idx, "BAD_MSG", "invalid look", &insp);
                return;
            }
            if (tmp[0] != '\0' && !sh_settings_card_look_fits(next.char_id, tmp)) {
                send_err_json(srv, idx, "BAD_MSG", "skin of another operator", &insp);
                return;
            }
            if (strcmp(next.look, tmp) != 0) {
                next.art_x = -1; next.art_y = -1; next.art_zoom = -1;
            }
            snprintf(next.look, sizeof(next.look), "%s", tmp);
            has_look_field = true;
        }
        (void)has_look_field;
        if (js_find_field(payload, payload_len, "avatarLook", &fv, &fl)) {
            char tmp[64];
            if (fl < 2u || fv[0] != '"' || !js_unescape_string(fv, fl, tmp, sizeof(tmp))) {
                send_err_json(srv, idx, "BAD_MSG", "invalid avatarLook", &insp);
                return;
            }
            if (tmp[0] != '\0' && !sh_settings_card_look_fits(next.avatar, tmp)) {
                send_err_json(srv, idx, "BAD_MSG", "skin of another operator", &insp);
                return;
            }
            snprintf(next.avatar_look, sizeof(next.avatar_look), "%s", tmp);
        }
        if (js_find_field(payload, payload_len, "bg", &fv, &fl)) {
            char tmp[64];
            if (fl < 2u || fv[0] != '"' || !js_unescape_string(fv, fl, tmp, sizeof(tmp))) {
                send_err_json(srv, idx, "BAD_MSG", "invalid bg", &insp);
                return;
            }
            if (tmp[0] != '\0' && (tmp[0] == '-' || strlen(tmp) > 48u)) {
                send_err_json(srv, idx, "BAD_MSG", "invalid bg id", &insp);
                return;
            }
            for (size_t k = 0; tmp[k]; k++) {
                unsigned char ch = (unsigned char)tmp[k];
                if (!isalnum(ch) && ch != '_' && ch != '-' && ch != '.' && ch != '/' && ch != ':') {
                    send_err_json(srv, idx, "BAD_MSG", "invalid bg id", &insp);
                    return;
                }
            }
            snprintf(next.bg, sizeof(next.bg), "%s", tmp);
        }
        if (js_find_field(payload, payload_len, "bgX", &fv, &fl)) {
            int64_t v = 0;
            if (!js_parse_i64(fv, fl, &v) || v < -1 || v > 100) { send_err_json(srv, idx, "BAD_MSG", "invalid bgX", &insp); return; }
            next.bg_x = (int16_t)v;
        }
        if (js_find_field(payload, payload_len, "bgY", &fv, &fl)) {
            int64_t v = 0;
            if (!js_parse_i64(fv, fl, &v) || v < -1 || v > 100) { send_err_json(srv, idx, "BAD_MSG", "invalid bgY", &insp); return; }
            next.bg_y = (int16_t)v;
        }
        if (js_find_field(payload, payload_len, "bgZoom", &fv, &fl)) {
            int64_t v = 0;
            if (!js_parse_i64(fv, fl, &v) || (v != -1 && (v < 100 || v > 400))) { send_err_json(srv, idx, "BAD_MSG", "invalid bgZoom", &insp); return; }
            next.bg_zoom = (int16_t)v;
        }
        bool any_art = false;
        int16_t ax = next.art_x, ay = next.art_y, az = next.art_zoom;
        if (js_find_field(payload, payload_len, "artX", &fv, &fl)) {
            int64_t v = 0;
            if (!js_parse_i64(fv, fl, &v) || v < -1 || v > 1000) { send_err_json(srv, idx, "BAD_MSG", "invalid artX", &insp); return; }
            ax = (int16_t)v; any_art = true;
        }
        if (js_find_field(payload, payload_len, "artY", &fv, &fl)) {
            int64_t v = 0;
            if (!js_parse_i64(fv, fl, &v) || v < -1 || v > 1000) { send_err_json(srv, idx, "BAD_MSG", "invalid artY", &insp); return; }
            ay = (int16_t)v; any_art = true;
        }
        if (js_find_field(payload, payload_len, "artZoom", &fv, &fl)) {
            int64_t v = 0;
            if (!js_parse_i64(fv, fl, &v) || (v != -1 && (v < 100 || v > 2500))) { send_err_json(srv, idx, "BAD_MSG", "invalid artZoom", &insp); return; }
            az = (int16_t)v; any_art = true;
        }
        if (any_art) {
            if (ax >= 0 && ay >= 0 && az >= 100) { next.art_x = ax; next.art_y = ay; next.art_zoom = az; }
            else { next.art_x = -1; next.art_y = -1; next.art_zoom = -1; }
        }
        if (js_find_field(payload, payload_len, "trophies", &fv, &fl)) {
            int64_t v = 0;
            if (!js_parse_i64(fv, fl, &v) || v < 0 || v > 1000000) { send_err_json(srv, idx, "BAD_MSG", "invalid trophies", &insp); return; }
            next.trophies = (uint32_t)v;
        }
        if (!next.bg[0]) { next.bg_x = -1; next.bg_y = -1; next.bg_zoom = -1; }
        if (!next.char_id[0]) { next.look[0] = '\0'; next.art_x = -1; next.art_y = -1; next.art_zoom = -1; }
        if (!next.avatar[0]) { next.avatar_look[0] = '\0'; }
        if (!conn_rl_take_heavy(srv, c, now_ms)) {
            srv->stats.rate_drops++;
            send_err_json(srv, idx, "RATE", "room.card too often", &insp);
            return;
        }
        next.has_card = (next.char_id[0] || next.avatar[0] || next.bg[0] || next.trophies > 0u) ? 1u : 0u;

        bool bcast = false;
        ShLobbyErr err = sh_lobby_set_card(srv->lobby, c->session_idx, &next, now_ms, &bcast);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "card changed too often", &insp);
            return;
        }
        if (bcast && s->room_idx >= 0) {
            broadcast_room_state(srv, s->room_idx, now_ms);
        }
        send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- state.resync ---- */
    if (type_eq(&insp, "state.resync")) {
        sh_delta_socket_reset(srv->delta, c->conn_id);
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (s && s->room_idx >= 0) {
            int32_t room_idx = s->room_idx;
            send_room_state_to_conn(srv, idx, room_idx, now_ms);
            if ((uint32_t)room_idx < srv->room_match_cap && srv->room_matches[room_idx].remote_match) {
                ShRoomMatch *rm = &srv->room_matches[room_idx];
                int32_t seat = room_match_find_seat(rm, c->session_idx);
                if (seat >= 0) {
                    srv_coord_reissue_and_send_bind(srv, idx, rm, seat, c->session_idx, now_ms);
                }
            } else if ((uint32_t)room_idx < srv->room_match_cap && srv->room_matches[room_idx].lm) {
                ShRoomMatch *rm = &srv->room_matches[room_idx];
                ShLiveMatch *lm = rm->lm;
                size_t len = sh_live_match_emit_public_json(lm, now_ms, srv->json_tmp, srv->json_tmp_cap);
                if (len >= srv->json_tmp_cap && json_tmp_ensure(srv, len + 1u)) {
                    len = sh_live_match_emit_public_json(lm, now_ms, srv->json_tmp, srv->json_tmp_cap);
                }
                if (len > 0u && len < srv->json_tmp_cap) {
                    (void)sh_server_send_text(srv, c->conn_id, srv->json_tmp, len, false);
                }
                int32_t seat = room_match_find_seat(rm, c->session_idx);
                if (seat >= 0 && seat < lm->match.num_players) {
                    len = sh_live_match_emit_private_json(lm, seat, srv->json_tmp, srv->json_tmp_cap);
                    if (len >= srv->json_tmp_cap && json_tmp_ensure(srv, len + 1u)) {
                        len = sh_live_match_emit_private_json(lm, seat, srv->json_tmp, srv->json_tmp_cap);
                    }
                    if (len > 0u && len < srv->json_tmp_cap) {
                        (void)sh_server_send_text(srv, c->conn_id, srv->json_tmp, len, false);
                    }
                }
                if (sh_phase_is_combat(lm->phase)) {
                    int32_t ws = (seat >= 0 && seat < lm->match.num_players)
                                     ? lm->seats[seat].watch_seat
                                     : rm_spec_get_watch_seat(rm, c->session_idx);
                    if (seat >= 0 && (lm->match.players[seat].eliminated || lm->seats[seat].left)) {
                        int32_t fs = sh_live_match_resolve_follow_seat(lm, lm->seats[seat].watch_pref_seat, seat);
                        if (fs >= 0) { lm->seats[seat].watch_seat = fs; ws = fs; }
                    }
                    srv_send_watch_snapshot(srv, c->conn_id, lm, ws, lm->phase == SH_PHASE_UNITE, false);
                } else if (lm->phase == SH_PHASE_PREP || lm->phase == SH_PHASE_SP_DRAFT || lm->phase == SH_PHASE_ROUND_START) {
                    bool is_follower = (seat < 0) || (seat >= 0 && (lm->match.players[seat].eliminated || lm->seats[seat].left));
                    if (is_follower) {
                        int32_t ws = (seat >= 0)
                                         ? sh_live_match_resolve_follow_seat(lm, lm->seats[seat].watch_pref_seat, seat)
                                         : rm_spec_get_watch_seat(rm, c->session_idx);
                        if (seat >= 0 && ws >= 0) lm->seats[seat].watch_seat = ws;
                        srv_send_watch_snapshot(srv, c->conn_id, lm, ws, false, true);
                    }
                } else if (lm->phase == SH_PHASE_RESULT) {
                    const char *rpid = (seat >= 0 && seat < lm->match.num_players) ? lm->player_ids[seat] : s->player_id;
                    len = sh_live_match_emit_result_json_for_seat(lm, seat, rpid, srv->json_tmp, srv->json_tmp_cap);
                    if (len >= srv->json_tmp_cap && json_tmp_ensure(srv, len + 1u)) {
                        len = sh_live_match_emit_result_json_for_seat(lm, seat, rpid, srv->json_tmp, srv->json_tmp_cap);
                    }
                    if (len > 0u && len < srv->json_tmp_cap) {
                        (void)sh_server_send_text(srv, c->conn_id, srv->json_tmp, len, false);
                    }
                }
            } else {
                srv_send_result_replay(srv, idx, s->room_idx, s);
            }
        }
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.create ---- */
    if (type_eq(&insp, "room.create")) {
        if (srv->has_online_limit) srv_sync_maintenance(srv, now_ms, false);
        ShLobbyRoomCreateOpts opts;
        memset(&opts, 0, sizeof(opts));
        opts.mode = SH_ROOM_COOP;
        opts.difficulty = SH_DIFF_NORMAL;
        opts.source = SH_SRC_PRIVATE;
        opts.enemy_hp_mul_x100 = 100u;
        opts.enemy_atk_mul_x100 = 100u;

        char mode_s[16];
        if (!js_get_string(payload, payload_len, "mode", mode_s, sizeof(mode_s))) {
            send_err_json(srv, idx, "BAD_MSG", "missing mode", &insp);
            return;
        }
        if (strcasecmp(mode_s, "solo") == 0) opts.mode = SH_ROOM_SOLO;
        else if (strcasecmp(mode_s, "coop") == 0) opts.mode = SH_ROOM_COOP;
        else {
            send_err_json(srv, idx, "BAD_MSG", "invalid mode", &insp);
            return;
        }
        {
            const uint8_t *dv = NULL; size_t dl = 0u;
            if (js_find_field(payload, payload_len, "difficulty", &dv, &dl)) {
                char diff_s[16];
                uint8_t d = SH_DIFF_NORMAL;
                if (dl < 2u || dv[0] != '"' || !js_unescape_string(dv, dl, diff_s, sizeof(diff_s)) ||
                    !parse_difficulty_str(diff_s, &d)) {
                    send_err_json(srv, idx, "BAD_MSG", "invalid difficulty", &insp);
                    return;
                }
                opts.difficulty = d;
            }
        }
        int64_t cap_v = 0;
        if (js_get_i64(payload, payload_len, "capacity", &cap_v)) {
            if (cap_v < 1 || cap_v > SH_LOBBY_MAX_SEATS) {
                send_err_json(srv, idx, "BAD_MSG", "invalid capacity", &insp);
                return;
            }
            opts.capacity = (uint8_t)cap_v;
        }
        bool b = false;
        if (js_get_bool(payload, payload_len, "listed", &b)) opts.listed = b ? 1u : 0u;
        if (js_get_bool(payload, payload_len, "test", &b))   opts.test   = b ? 1u : 0u;
        if (js_get_bool(payload, payload_len, "modded", &b)) opts.modded = b ? 1u : 0u;
        if (js_get_bool(payload, payload_len, "soloUnlimited", &b)) opts.solo_unlimited = b ? 1u : 0u;

        char mid_s[SH_MODE_ID_MAX];
        if (js_get_string(payload, payload_len, "modeId", mid_s, sizeof(mid_s)) && mid_s[0]) {
            opts.mode_id = mid_s;
        }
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
        if (js_find_field(payload, payload_len, "experimental", &exp_v, &exp_vl)) {
            if (exp_vl < 2u || exp_v[0] != '{') {
                send_err_json(srv, idx, "BAD_MSG", "experimental must be an object", &insp);
                return;
            }
            int64_t pcap = 0;
            if (js_get_i64(exp_v, exp_vl, "playerCapacity", &pcap)) {
                if (pcap != 4 && pcap != 8 && pcap != 12 && pcap != 16 && pcap != 20) {
                    send_err_json(srv, idx, "BAD_MSG", "invalid playerCapacity", &insp);
                    return;
                }
            }
            if (!parse_experimental_obj(exp_v, exp_vl, &opts.exp_flags, &opts.capacity,
                                        &opts.enemy_hp_mul_x100, &opts.enemy_atk_mul_x100,
                                        opts.enemy_hp_plan, &opts.enemy_hp_plan_len)) {
                send_err_json(srv, idx, "BAD_MSG", "invalid experimental options", &insp);
                return;
            }
            if ((opts.exp_flags & SH_EXP_PRIVATE_ONLY_MASK) != 0u) {
                send_err_json(srv, idx, "BAD_MSG", "private-only experimental option not allowed at create", &insp);
                return;
            }
        }
        if (opts.mode == SH_ROOM_COOP && opts.capacity > SH_LOBBY_DEFAULT_CAPACITY) {
            const ShSession *cs = sh_lobby_get_session(srv->lobby, c->session_idx);
            if (!sh_exp_valid_capacity(opts.mode, opts.capacity) || !cs || !cs->supports_capacity) {
                send_err_json(srv, idx, "BAD_MSG", "playerCapacityVersion required", &insp);
                return;
            }
        }

        ShLobbyErr err = SH_LOBBY_OK;
        int32_t room_idx = sh_lobby_create_room(srv->lobby, c->session_idx, &opts, now_ms, &err);
        if (room_idx < 0) {
            send_err_json(srv, idx, lobby_err_code(err), "room create failed", &insp);
            return;
        }
        broadcast_room_state(srv, room_idx, now_ms);
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.join ---- */
    if (type_eq(&insp, "room.join")) {
        char code[8];
        if (!js_get_string(payload, payload_len, "code", code, sizeof(code)) || strlen(code) != 4u) {
            send_err_json(srv, idx, "BAD_MSG", "missing 4-char room code", &insp);
            return;
        }
        for (int k = 0; k < 4; k++) code[k] = (char)toupper((unsigned char)code[k]);
        if (!sh_room_code_valid(code)) {
            send_err_json(srv, idx, "BAD_MSG", "invalid room code", &insp);
            return;
        }
        uint32_t key = sh_room_code_pack(code);
        {
            int32_t tr_idx = sh_lobby_find_room_by_key(srv->lobby, key);
            const ShRoom *tr = (tr_idx >= 0) ? sh_lobby_get_room(srv->lobby, tr_idx) : NULL;
            const ShSession *js = sh_lobby_get_session(srv->lobby, c->session_idx);
            if (tr && tr->capacity > SH_LOBBY_DEFAULT_CAPACITY && (!js || !js->supports_capacity)) {
                send_err_json(srv, idx, "BAD_MSG", "playerCapacityVersion required", &insp);
                return;
            }
        }
        ShLobbyErr err = sh_lobby_join_room(srv->lobby, c->session_idx, key, now_ms);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "room join failed", &insp);
            return;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (s && s->room_idx >= 0) {
            const ShRoom *jr = sh_lobby_get_room(srv->lobby, s->room_idx);
            bool voided = (jr && jr->version_vote_voided);
            if (voided) ((ShRoom *)jr)->version_vote_voided = 0u;
            broadcast_room_state(srv, s->room_idx, now_ms);
            if (voided) {
                static const char vn[] =
                    "{\"t\":\"m.toast\",\"text\":\"\xe5\x90\x8c\xe7\x9b\x9f\xe6\x88\x90\xe5\x91\x98\xe6\x9c\x89\xe5\x8f\x98\xe5\x8a\xa8\xef\xbc\x8c\xe5\x88\x87\xe6\x8d\xa2\xe7\x89\x88\xe6\x9c\xac\xe6\x8a\x95\xe7\xa5\xa8\xe5\xb7\xb2\xe5\x8f\x96\xe6\xb6\x88\",\"kind\":\"warn\"}";
                broadcast_room_text(srv, s->room_idx, vn, sizeof(vn) - 1u);
            }
        }
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.leave ---- */
    if (type_eq(&insp, "room.leave")) {
        bool nook = false;
        if (srv->cfg.role == SH_ROLE_COORDINATOR) (void)js_get_bool(payload, payload_len, "_nook", &nook);
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        int32_t prev_room = s ? s->room_idx : -1;
        bool disposed = false;
        ShLobbyErr err = sh_lobby_leave_room(srv->lobby, c->session_idx, now_ms, &disposed);
        if (err != SH_LOBBY_OK) {
            if (!nook) send_err_json(srv, idx, lobby_err_code(err), "room leave failed", &insp);
            return;
        }
        if (disposed && prev_room >= 0) {
            room_match_dispose_ex(srv, prev_room, nook ? idx : -1);
        } else if (!disposed && prev_room >= 0) {
            if (!nook && srv->cfg.role == SH_ROLE_COORDINATOR &&
                (uint32_t)prev_room < srv->room_match_cap &&
                srv->room_matches[prev_room].remote_match) {
                srv_coord_send_unbind_to_conn(srv, idx, srv->room_matches[prev_room].remote_match_id);
            }
            const ShRoom *lr = sh_lobby_get_room(srv->lobby, prev_room);
            bool voided = (lr && lr->version_vote_voided);
            if (voided) ((ShRoom *)lr)->version_vote_voided = 0u;
            broadcast_room_state(srv, prev_room, now_ms);
            if (voided) {
                static const char vn[] =
                    "{\"t\":\"m.toast\",\"text\":\"\xe5\x90\x8c\xe7\x9b\x9f\xe6\x88\x90\xe5\x91\x98\xe6\x9c\x89\xe5\x8f\x98\xe5\x8a\xa8\xef\xbc\x8c\xe5\x88\x87\xe6\x8d\xa2\xe7\x89\x88\xe6\x9c\xac\xe6\x8a\x95\xe7\xa5\xa8\xe5\xb7\xb2\xe5\x8f\x96\xe6\xb6\x88\",\"kind\":\"warn\"}";
                broadcast_room_text(srv, prev_room, vn, sizeof(vn) - 1u);
            }
        }
        if (!nook) send_ok_json(srv, idx, 0u, &insp);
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
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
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
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.removeBot ---- */
    if (type_eq(&insp, "room.removeBot")) {
        int64_t seat = -1;
        if (!js_get_i64(payload, payload_len, "seat", &seat) || seat < 0 || seat >= SH_LOBBY_MAX_SEATS) {
            send_err_json(srv, idx, "BAD_MSG", "invalid seat index", &insp);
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
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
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
        ShEnemyHpSeg hp_plan[SH_MAX_HP_PLAN_SEGS];
        memset(hp_plan, 0, sizeof(hp_plan));
        uint8_t hp_plan_len = 0u;

        const uint8_t *exp_v = NULL;
        size_t exp_vl = 0u;
        bool exp_ok = false;
        if (js_find_field(payload, payload_len, "experimental", &exp_v, &exp_vl) &&
            exp_vl >= 2u && exp_v[0] == '{') {
            exp_ok = parse_experimental_obj(exp_v, exp_vl, &exp_flags, &new_cap, &hp_mul, &atk_mul,
                                            hp_plan, &hp_plan_len);
        } else {
            exp_ok = parse_experimental_obj(payload, payload_len, &exp_flags, &new_cap, &hp_mul, &atk_mul,
                                            hp_plan, &hp_plan_len);
        }
        if (!exp_ok) {
            send_err_json(srv, idx, "BAD_MSG", "invalid experimental options", &insp);
            return;
        }

        ShLobbyErr err = sh_lobby_set_experimental_ex(
            srv->lobby, c->session_idx, exp_flags, new_cap, hp_mul, atk_mul,
            hp_plan, hp_plan_len);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "set experimental failed", &insp);
            return;
        }
        if (s && s->room_idx >= 0) {
            broadcast_room_state(srv, s->room_idx, now_ms);
        }
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.setListed ---- */
    if (type_eq(&insp, "room.setListed")) {
        bool listed = false;
        if (!js_get_bool(payload, payload_len, "listed", &listed)) {
            send_err_json(srv, idx, "BAD_MSG", "missing listed bool", &insp);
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
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.setDifficulty ---- */
    if (type_eq(&insp, "room.setDifficulty")) {
        char diff_s[16];
        uint8_t d = SH_DIFF_NORMAL;
        if (!js_get_string(payload, payload_len, "difficulty", diff_s, sizeof(diff_s)) ||
            !parse_difficulty_str(diff_s, &d)) {
            send_err_json(srv, idx, "BAD_MSG", "invalid difficulty", &insp);
            return;
        }
        ShLobbyErr err = sh_lobby_set_difficulty(srv->lobby, c->session_idx, d);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "set difficulty failed", &insp);
            return;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (s && s->room_idx >= 0) {
            broadcast_room_state(srv, s->room_idx, now_ms);
        }
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.setMode (accepts {mode:"solo"|"coop"} and/or {modeId:"mode_single_*"|"mode_multi_*"}) ---- */
    if (type_eq(&insp, "room.setMode")) {
        char mode_s[16] = "";
        char mid_s[SH_MODE_ID_MAX] = "";
        bool has_mode = js_get_string(payload, payload_len, "mode", mode_s, sizeof(mode_s)) && mode_s[0] != '\0';
        bool has_mid  = js_get_string(payload, payload_len, "modeId", mid_s, sizeof(mid_s)) && mid_s[0] != '\0';
        ShLobbyErr err = SH_LOBBY_ERR_BAD_MSG;
        if (has_mode) {
            uint8_t nm = SH_ROOM_COOP;
            if (strcasecmp(mode_s, "solo") == 0) nm = SH_ROOM_SOLO;
            else if (strcasecmp(mode_s, "coop") == 0) nm = SH_ROOM_COOP;
            else {
                send_err_json(srv, idx, "BAD_MSG", "invalid mode", &insp);
                return;
            }
            err = sh_lobby_set_mode(srv->lobby, c->session_idx, nm);
            if (err == SH_LOBBY_OK && has_mid) {
                err = sh_lobby_set_mode_id(srv->lobby, c->session_idx, mid_s);
            }
        } else if (has_mid) {
            err = sh_lobby_set_mode_id(srv->lobby, c->session_idx, mid_s);
        } else {
            send_err_json(srv, idx, "BAD_MSG", "missing mode or modeId", &insp);
            return;
        }
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "set mode failed", &insp);
            return;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (s && s->room_idx >= 0) {
            broadcast_room_state(srv, s->room_idx, now_ms);
        }
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.setSoloUnlimited ---- */
    if (type_eq(&insp, "room.setSoloUnlimited")) {
        bool on = false;
        if (!js_get_bool(payload, payload_len, "on", &on) &&
            !js_get_bool(payload, payload_len, "enabled", &on)) {
            send_err_json(srv, idx, "BAD_MSG", "missing on bool", &insp);
            return;
        }
        ShLobbyErr err = sh_lobby_set_solo_unlimited(srv->lobby, c->session_idx, on);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "set soloUnlimited failed", &insp);
            return;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (s && s->room_idx >= 0) {
            broadcast_room_state(srv, s->room_idx, now_ms);
        }
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.setBotBand ---- */
    if (type_eq(&insp, "room.setBotBand")) {
        int64_t seat = -1;
        if (!js_get_i64(payload, payload_len, "seat", &seat) || seat < 0 || seat >= SH_LOBBY_MAX_SEATS) {
            send_err_json(srv, idx, "BAD_MSG", "invalid seat index", &insp);
            return;
        }
        const uint8_t *bv = NULL;
        size_t bl = 0u;
        if (js_find_field(payload, payload_len, "bandId", &bv, &bl)) {
            bool is_null = (bl == 4u && memcmp(bv, "null", 4u) == 0);
            bool is_str  = (bl >= 2u && bv[0] == '"');
            if (!is_null && !is_str) {
                send_err_json(srv, idx, "BAD_MSG", "bandId must be string or null", &insp);
                return;
            }
        }
        char band_s[SH_BAND_ID_MAX] = "";
        bool has_band = js_get_string(payload, payload_len, "bandId", band_s, sizeof(band_s)) ||
                        js_get_string(payload, payload_len, "band", band_s, sizeof(band_s));
        ShLobbyErr err = sh_lobby_set_bot_band(
            srv->lobby, c->session_idx, (int8_t)seat, (has_band && band_s[0]) ? band_s : NULL);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "set bot band failed", &insp);
            return;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (s && s->room_idx >= 0) {
            broadcast_room_state(srv, s->room_idx, now_ms);
        }
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.setAiPicksLast ---- */
    if (type_eq(&insp, "room.setAiPicksLast")) {
        bool on = false;
        if (!js_get_bool(payload, payload_len, "on", &on) &&
            !js_get_bool(payload, payload_len, "enabled", &on)) {
            send_err_json(srv, idx, "BAD_MSG", "missing on bool", &insp);
            return;
        }
        ShLobbyErr err = sh_lobby_set_ai_picks_last(srv->lobby, c->session_idx, on);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "set aiPicksLast failed", &insp);
            return;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (s && s->room_idx >= 0) {
            broadcast_room_state(srv, s->room_idx, now_ms);
        }
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.setAiTakeover ---- */
    if (type_eq(&insp, "room.setAiTakeover")) {
        bool on = false;
        if (!js_get_bool(payload, payload_len, "on", &on) &&
            !js_get_bool(payload, payload_len, "enabled", &on)) {
            send_err_json(srv, idx, "BAD_MSG", "missing on bool", &insp);
            return;
        }
        ShLobbyErr err = sh_lobby_set_ai_takeover(srv->lobby, c->session_idx, on);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "set aiTakeover failed", &insp);
            return;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (s && s->room_idx >= 0) {
            broadcast_room_state(srv, s->room_idx, now_ms);
        }
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.aiRequest (spectator requests takeover of an active AI seat during PREP) ---- */
    if (type_eq(&insp, "room.aiRequest")) {
        char bot_id[SH_PLAYER_ID_MAX] = "";
        if (!js_get_string(payload, payload_len, "botId", bot_id, sizeof(bot_id)) || !bot_id[0]) {
            send_err_json(srv, idx, "BAD_MSG", "missing botId", &insp);
            return;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (!s || s->room_idx < 0 || !s->is_spectator) {
            send_err_json(srv, idx, "BAD_TARGET", "a spectator must select an active AI", &insp);
            return;
        }
        int32_t ridx = s->room_idx;
        ShRoom *r = (ShRoom *)sh_lobby_get_room(srv->lobby, ridx);
        ShRoomMatch *rm = ((uint32_t)ridx < srv->room_match_cap) ? &srv->room_matches[ridx] : NULL;
        if (!r || !r->ai_takeover || r->mode != SH_ROOM_COOP || r->modded ||
            !rm || !rm->lm || rm->lm->phase != SH_PHASE_PREP) {
            send_err_json(srv, idx, "BAD_TARGET", "AI handover requires preparation in an original-content match", &insp);
            return;
        }
        /* Find matching alive bot seat in live match */
        int32_t bot_mseat = -1;
        for (int32_t ms = 0; ms < rm->seat_count; ms++) {
            if (rm->lm->match.players[ms].is_bot && !rm->lm->seats[ms].left &&
                !rm->lm->match.players[ms].eliminated &&
                strcmp(rm->lm->player_ids[ms], bot_id) == 0) {
                bot_mseat = ms;
                break;
            }
        }
        if (bot_mseat < 0) {
            send_err_json(srv, idx, "BAD_TARGET", "a spectator must select an active AI", &insp);
            return;
        }
        /* Check no pending vote for same applicant or same bot */
        int free_slot = -1;
        for (uint32_t vi = 0u; vi < SH_AI_TAKEOVER_MAX_VOTES; vi++) {
            ShAiTakeoverVote *v = &r->ai_takeover_votes[vi];
            if (v->active && now_ms >= v->expires_ms) v->active = 0u;
            if (v->active) {
                if (v->applicant_session_idx == c->session_idx || strcmp(v->bot_id, bot_id) == 0) {
                    send_err_json(srv, idx, "BAD_TARGET", "request already pending", &insp);
                    return;
                }
            } else if (free_slot < 0) {
                free_slot = (int)vi;
            }
        }
        if (free_slot < 0) {
            send_err_json(srv, idx, "BAD_TARGET", "too many pending requests", &insp);
            return;
        }
        /* Collect eligible voters: online non-autoplay human seats (fallback to host) */
        ShAiTakeoverVote *v = &r->ai_takeover_votes[free_slot];
        memset(v, 0, sizeof(*v));
        for (int32_t ms = 0; ms < rm->seat_count && v->eligible_count < SH_LOBBY_MAX_SEATS; ms++) {
            if (!rm->lm->match.players[ms].is_bot && !rm->lm->seats[ms].left &&
                rm->lm->seats[ms].connected && !rm->lm->seats[ms].autoplay && rm->lm->player_ids[ms][0]) {
                snprintf(v->eligible_ids[v->eligible_count++], SH_PLAYER_ID_MAX, "%s", rm->lm->player_ids[ms]);
            }
        }
        if (v->eligible_count == 0u && r->host_session_idx >= 0) {
            const ShSession *hs = sh_lobby_get_session(srv->lobby, r->host_session_idx);
            if (hs && hs->connected) {
                snprintf(v->eligible_ids[v->eligible_count++], SH_PLAYER_ID_MAX, "%s", hs->player_id);
            }
        }
        if (v->eligible_count == 0u) {
            send_err_json(srv, idx, "BAD_TARGET", "no online voter available", &insp);
            return;
        }
        v->active = 1u;
        v->vote_id = ++r->ai_takeover_seq;
        v->applicant_session_idx = c->session_idx;
        snprintf(v->applicant_id, sizeof(v->applicant_id), "%s", s->player_id);
        snprintf(v->applicant_name, sizeof(v->applicant_name), "%s", s->name);
        snprintf(v->bot_id, sizeof(v->bot_id), "%s", bot_id);
        v->round = rm->lm->round;
        v->expires_ms = now_ms + 30000;
        r->dirty_gen++;
        broadcast_room_state(srv, ridx, now_ms);
        send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.aiVote (human teammate votes approve/reject on AI takeover) ---- */
    if (type_eq(&insp, "room.aiVote")) {
        char vid_s[24] = "";
        bool approve = false;
        if (!js_get_string(payload, payload_len, "voteId", vid_s, sizeof(vid_s)) ||
            !js_get_bool(payload, payload_len, "approve", &approve)) {
            send_err_json(srv, idx, "BAD_MSG", "missing voteId or approve", &insp);
            return;
        }
        uint32_t vid = (uint32_t)strtoul(vid_s, NULL, 10);
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (!s || s->room_idx < 0) {
            send_err_json(srv, idx, "NOT_IN_ROOM", "not in room", &insp);
            return;
        }
        int32_t ridx = s->room_idx;
        ShRoom *r = (ShRoom *)sh_lobby_get_room(srv->lobby, ridx);
        ShRoomMatch *rm = ((uint32_t)ridx < srv->room_match_cap) ? &srv->room_matches[ridx] : NULL;
        if (!r || !r->ai_takeover || !rm || !rm->lm || rm->lm->phase != SH_PHASE_PREP) {
            send_err_json(srv, idx, "BAD_TARGET", "AI handover requires preparation", &insp);
            return;
        }
        ShAiTakeoverVote *v = NULL;
        for (uint32_t vi = 0u; vi < SH_AI_TAKEOVER_MAX_VOTES; vi++) {
            if (r->ai_takeover_votes[vi].active && r->ai_takeover_votes[vi].vote_id == vid) {
                if (now_ms >= r->ai_takeover_votes[vi].expires_ms || r->ai_takeover_votes[vi].round != rm->lm->round) {
                    r->ai_takeover_votes[vi].active = 0u;
                    broadcast_room_state(srv, ridx, now_ms);
                    break;
                }
                v = &r->ai_takeover_votes[vi];
                break;
            }
        }
        if (!v) {
            send_err_json(srv, idx, "BAD_TARGET", "request expired", &insp);
            return;
        }
        int32_t eidx = -1;
        for (uint8_t ei = 0u; ei < v->eligible_count; ei++) {
            if (strcmp(v->eligible_ids[ei], s->player_id) == 0) { eidx = (int32_t)ei; break; }
        }
        if (eidx < 0) {
            send_err_json(srv, idx, "BAD_TARGET", "only online human room teammates can vote", &insp);
            return;
        }
        uint32_t bit = UINT32_C(1) << (uint32_t)eidx;
        if (approve) { v->no_mask &= ~bit; v->yes_mask |= bit; }
        else         { v->yes_mask &= ~bit; v->no_mask |= bit; }
        uint32_t req = (uint32_t)(v->eligible_count / 2u) + 1u;
        uint32_t yes_cnt = (uint32_t)__builtin_popcount(v->yes_mask);
        uint32_t no_cnt  = (uint32_t)__builtin_popcount(v->no_mask);
        if (no_cnt >= req) {
            v->active = 0u;
            r->dirty_gen++;
            broadcast_room_state(srv, ridx, now_ms);
            send_ok_json(srv, idx, 0u, &insp);
            return;
        }
        if (yes_cnt >= req) {
            int32_t app_sidx = v->applicant_session_idx;
            char bot_pid[SH_PLAYER_ID_MAX];
            char app_name[SH_PLAYER_NAME_MAX];
            snprintf(bot_pid, sizeof(bot_pid), "%s", v->bot_id);
            snprintf(app_name, sizeof(app_name), "%s", v->applicant_name);
            v->active = 0u;
            /* Find live match bot seat and applicant connection */
            int32_t bot_mseat = -1;
            for (int32_t ms = 0; ms < rm->seat_count; ms++) {
                if (rm->lm->match.players[ms].is_bot && !rm->lm->seats[ms].left &&
                    !rm->lm->match.players[ms].eliminated &&
                    strcmp(rm->lm->player_ids[ms], bot_pid) == 0) {
                    bot_mseat = ms;
                    break;
                }
            }
            int32_t app_cidx = (app_sidx >= 0 && (uint32_t)app_sidx < srv->session_map_cap)
                             ? srv->session_to_conn[app_sidx] : -1;
            if (bot_mseat < 0 || app_cidx < 0 || !srv->conns[app_cidx].active) {
                broadcast_room_state(srv, ridx, now_ms);
                send_err_json(srv, idx, "BAD_TARGET", "AI handover unavailable", &insp);
                return;
            }
            const ShSession *app_s_pre = sh_lobby_get_session(srv->lobby, app_sidx);
            char prev_pid[SH_PLAYER_ID_MAX];
            snprintf(prev_pid, sizeof(prev_pid), "%s", app_s_pre ? app_s_pre->player_id : "");
            bool app_owner = (app_s_pre && app_s_pre->owner != 0u);
            int8_t rseat = -1;
            if (sh_lobby_rebind_ai_seat(srv->lobby, ridx, app_sidx, bot_pid, &rseat) != SH_LOBBY_OK) {
                broadcast_room_state(srv, ridx, now_ms);
                send_err_json(srv, idx, "BAD_TARGET", "AI handover unavailable", &insp);
                return;
            }
            rm->seat_sessions[bot_mseat] = app_sidx;
            (void)sh_live_match_adopt_ai_seat(rm->lm, bot_mseat, app_name);
            sh_live_match_bind_socket(rm->lm, bot_mseat, srv->conns[app_cidx].conn_id);
            /* Send repeated welcome with takeoverFrom + new playerId so browser adopts AI seat without backToLobby() */
            sh_delta_socket_reset(srv->delta, srv->conns[app_cidx].conn_id);
            const char *tok = ((uint32_t)app_sidx < srv->session_map_cap) ? srv->session_tokens[app_sidx] : "";
            char esc_p[SH_PLAYER_ID_MAX * 2], esc_prev[SH_PLAYER_ID_MAX * 2], esc_n[SH_PLAYER_NAME_MAX * 2];
            json_escape_str(esc_p, sizeof(esc_p), bot_pid);
            json_escape_str(esc_prev, sizeof(esc_prev), prev_pid);
            json_escape_str(esc_n, sizeof(esc_n), app_name);
            const char *van_cs = srv->versions ? sh_versions_vanilla_cs(srv->versions) : SH_LOBBY_VANILLA_CS;
            const char *kitted = srv->diy_kitted_json ? srv->diy_kitted_json : "[]";
            const char *owner_frag = app_owner ? ",\"owner\":true" : "";
            char spec_frag[32];
            spec_frag[0] = '\0';
            uint32_t max_spec = sh_lobby_max_spectators(srv->lobby);
            if (max_spec > 0u && max_spec != SH_LOBBY_DEFAULT_MAX_SPECTATORS) {
                snprintf(spec_frag, sizeof(spec_frag), ",\"maxSpectators\":%u", (unsigned)max_spec);
            }
            char ver_frag[2048];
            ver_frag[0] = '\0';
            if (srv->versions && sh_versions_has_non_default(srv->versions)) {
                char varr[1920];
                int32_t vn = sh_versions_emit_welcome_array(srv->versions, varr, sizeof(varr));
                if (vn > 0) snprintf(ver_frag, sizeof(ver_frag), ",\"versions\":%s", varr);
            }
            size_t need = srv->diy_kitted_len + 2560u;
            if (json_tmp_ensure(srv, need)) {
                int wn = snprintf(srv->json_tmp, srv->json_tmp_cap,
                                  "{\"t\":\"welcome\",\"playerId\":\"%s\",\"takeoverFrom\":\"%s\",\"token\":\"%s\","
                                  "\"name\":\"%s\",\"serverNow\":%lld,\"version\":1,\"resumed\":true%s%s,"
                                  "\"diyKitted\":%s,\"content\":{\"vanilla\":\"%s\"}%s,"
                                  "\"queueRules\":[\"standard\",\"experimental\",\"custom\"]}",
                                  esc_p, esc_prev, tok, esc_n, (long long)now_ms, owner_frag, spec_frag,
                                  kitted, van_cs, ver_frag);
                if (wn > 0 && (size_t)wn < srv->json_tmp_cap) {
                    (void)conn_send_ws_frame(srv, app_cidx, SH_WS_OP_TEXT, (const uint8_t *)srv->json_tmp, (size_t)wn, false);
                }
            }
            broadcast_room_state(srv, ridx, now_ms);
            flush_match_dirty(srv, rm, now_ms);
            send_ok_json(srv, idx, 0u, &insp);
            return;
        }
        r->dirty_gen++;
        broadcast_room_state(srv, ridx, now_ms);
        send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.voteRevival (replaced by room.setExperimental) ---- */
    if (type_eq(&insp, "room.voteRevival")) {
        send_err_json(srv, idx, "BAD_MSG",
                      "revival voting was replaced by room experimental options", &insp);
        return;
    }

    /* ---- room.kick ---- */
    if (type_eq(&insp, "room.kick")) {
        int64_t seat = -1;
        if (!js_get_i64(payload, payload_len, "seat", &seat) || seat < 0 || seat >= SH_LOBBY_MAX_SEATS) {
            send_err_json(srv, idx, "BAD_MSG", "invalid seat index", &insp);
            return;
        }
        char target_pid[SH_PLAYER_ID_MAX] = "";
        if (!js_get_string(payload, payload_len, "playerId", target_pid, sizeof(target_pid)) ||
            target_pid[0] == '\0') {
            send_err_json(srv, idx, "BAD_MSG", "missing playerId", &insp);
            return;
        }
        const ShSession *hs = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (hs && hs->room_idx >= 0) {
            const ShRoom *kr = sh_lobby_get_room(srv->lobby, hs->room_idx);
            if (kr && kr->host_session_idx == c->session_idx && !kr->in_match && !kr->queued &&
                (uint8_t)seat < kr->capacity) {
                const ShSeat *kst = &kr->seats[seat];
                if (kst->occupied && !kst->is_bot) {
                    if (kst->session_idx == c->session_idx) {
                        send_err_json(srv, idx, "BAD_TARGET", "cannot kick yourself", &insp);
                        return;
                    }
                    if (strcmp(kst->player_id, target_pid) != 0) {
                        send_err_json(srv, idx, "BAD_TARGET", "seat changed hands", &insp);
                        return;
                    }
                }
            }
        }
        int32_t kicked_sidx = -1;
        ShLobbyErr err = sh_lobby_kick_seat(
            srv->lobby, c->session_idx, (int8_t)seat,
            target_pid, now_ms, &kicked_sidx);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "kick failed", &insp);
            return;
        }
        if (kicked_sidx >= 0 && (uint32_t)kicked_sidx < srv->session_map_cap) {
            int32_t kcidx = srv->session_to_conn[kicked_sidx];
            if (kcidx >= 0 && srv->conns[kcidx].active && srv->conns[kcidx].state == SH_CONN_WS) {
                static const char closed_msg[] = "{\"t\":\"room.closed\",\"reason\":\"kicked\"}";
                (void)conn_send_ws_frame(srv, kcidx, SH_WS_OP_TEXT,
                                         (const uint8_t *)closed_msg, sizeof(closed_msg) - 1u, false);
            } else if (srv->session_kicked) {
                srv->session_kicked[kicked_sidx] = 1u;
            }
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (s && s->room_idx >= 0) {
            broadcast_room_state(srv, s->room_idx, now_ms);
        }
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.removeSpectator ---- */
    if (type_eq(&insp, "room.removeSpectator")) {
        char target_pid[SH_PLAYER_ID_MAX] = "";
        if (!js_get_string(payload, payload_len, "playerId", target_pid, sizeof(target_pid)) ||
            target_pid[0] == '\0') {
            send_err_json(srv, idx, "BAD_MSG", "missing playerId", &insp);
            return;
        }
        int32_t rem_sidx = -1;
        ShLobbyErr err = sh_lobby_remove_spectator(srv->lobby, c->session_idx, target_pid, &rem_sidx);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "remove spectator failed", &insp);
            return;
        }
        if (rem_sidx >= 0 && (uint32_t)rem_sidx < srv->session_map_cap) {
            int32_t rcidx = srv->session_to_conn[rem_sidx];
            if (rcidx >= 0 && srv->conns[rcidx].active && srv->conns[rcidx].state == SH_CONN_WS) {
                if (srv->cfg.role == SH_ROLE_COORDINATOR) {
                    srv_coord_send_unbind_to_conn(srv, rcidx, 0u);
                }
                static const char closed_msg[] = "{\"t\":\"room.closed\",\"reason\":\"kicked\"}";
                (void)conn_send_ws_frame(srv, rcidx, SH_WS_OP_TEXT,
                                         (const uint8_t *)closed_msg, sizeof(closed_msg) - 1u, false);
            }
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (s && s->room_idx >= 0) {
            broadcast_room_state(srv, s->room_idx, now_ms);
        }
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.rerollSetup & room.cancelReroll ---- */
    if (type_eq(&insp, "room.rerollSetup") || type_eq(&insp, "room.cancelReroll")) {
        bool is_cancel = type_eq(&insp, "room.cancelReroll");
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (!s || s->room_idx < 0) {
            send_err_json(srv, idx, "NOT_IN_ROOM", "not in a room", &insp);
            return;
        }
        if (s->is_spectator) {
            send_err_json(srv, idx, "SPECTATOR", "spectators cannot reroll setup", &insp);
            return;
        }
        const ShRoom *r = sh_lobby_get_room(srv->lobby, s->room_idx);
        if (!r) {
            send_err_json(srv, idx, "ROOM_NOT_FOUND", "room not found", &insp);
            return;
        }
        if (is_cancel && r->host_session_idx != c->session_idx) {
            send_err_json(srv, idx, "NOT_HOST", "only host can cancel reroll", &insp);
            return;
        }
        int32_t room_idx = s->room_idx;
        if ((uint32_t)room_idx >= srv->room_match_cap || !srv->room_matches[room_idx].lm) {
            send_err_json(srv, idx, "WRONG_PHASE", "no active match in room", &insp);
            return;
        }
        ShRoomMatch *rm = &srv->room_matches[room_idx];
        ShLiveMatch *lm = rm->lm;
        int32_t mseat = -1;
        for (int32_t i = 0; i < rm->seat_count; i++) {
            if (rm->seat_sessions[i] == c->session_idx) { mseat = i; break; }
        }
        if (mseat < 0) {
            send_err_json(srv, idx, "NOT_IN_ROOM", "not seated in match", &insp);
            return;
        }
        ShLiveErr rerr;
        if (!is_cancel) {
            int64_t rev = -1;
            if (!js_get_i64(payload, payload_len, "setupRevision", &rev)) {
                (void)js_get_i64(payload, payload_len, "revision", &rev);
            }
            rerr = sh_live_match_request_setup_reroll(lm, mseat, (int32_t)rev, now_ms);
        } else {
            int64_t vid = 0;
            (void)js_get_i64(payload, payload_len, "voteId", &vid);
            rerr = sh_live_match_cancel_setup_reroll(lm, mseat, vid > 0 ? (uint32_t)vid : 0u, now_ms);
        }
        if (rerr != SH_LIVE_OK) {
            send_err_json(srv, idx,
                          rerr == SH_LIVE_ERR_BAD_TARGET ? "BAD_TARGET" : "WRONG_PHASE",
                          is_cancel ? "cancel reroll rejected" : "reroll rejected",
                          &insp);
            return;
        }
        flush_match_dirty(srv, rm, now_ms);
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.like ---- */
    if (type_eq(&insp, "room.like")) {
        char target_pid[SH_PLAYER_ID_MAX] = "";
        if (!js_get_string(payload, payload_len, "playerId", target_pid, sizeof(target_pid)) ||
            target_pid[0] == '\0') {
            send_err_json(srv, idx, "BAD_MSG", "missing playerId", &insp);
            return;
        }
        char lbuf[1024];
        int32_t llen = 0;
        ShLobbyErr err = sh_lobby_like(srv->lobby, c->session_idx, target_pid, lbuf, sizeof(lbuf), &llen);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "like failed", &insp);
            return;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (s && s->room_idx >= 0 && llen > 0 && (size_t)llen < sizeof(lbuf)) {
            broadcast_room_text(srv, s->room_idx, lbuf, (size_t)llen);
        }
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.setPlugins ---- */
    if (type_eq(&insp, "room.setPlugins")) {
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (!s || s->room_idx < 0) {
            send_err_json(srv, idx, "NOT_IN_ROOM", "not in a room", &insp);
            return;
        }
        const ShRoom *r = sh_lobby_get_room(srv->lobby, s->room_idx);
        if (!r) {
            send_err_json(srv, idx, "ROOM_NOT_FOUND", "room not found", &insp);
            return;
        }
        if (r->host_session_idx != c->session_idx) {
            send_err_json(srv, idx, "NOT_HOST", "only host can set plugins", &insp);
            return;
        }
        if (r->in_match) {
            send_err_json(srv, idx, "ROOM_STARTED", "room already in match", &insp);
            return;
        }
        if (r->queued) {
            send_err_json(srv, idx, "QUEUED", "room is queued", &insp);
            return;
        }
        if (r->version_vote_active) {
            send_err_json(srv, idx, "VERSION_VOTE", "version vote in progress", &insp);
            return;
        }
        const uint8_t *parr = NULL;
        size_t plen = 0u;
        if (!js_find_field(payload, payload_len, "plugins", &parr, &plen) || plen < 2u || parr[0] != '[') {
            send_err_json(srv, idx, "BAD_MSG", "missing plugins array", &insp);
            return;
        }
        size_t ppos = js_skip_ws(parr, plen, 1u);
        if (ppos < plen && parr[ppos] != ']') {
            send_err_json(srv, idx, "PLUGIN_UNKNOWN", "plugin not installed", &insp);
            return;
        }
        broadcast_room_state(srv, s->room_idx, now_ms);
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.proposeVersion ---- */
    if (type_eq(&insp, "room.proposeVersion")) {
        char ver_s[SH_VERSION_STR_MAX] = "";
        if (!js_get_string(payload, payload_len, "version", ver_s, sizeof(ver_s)) || ver_s[0] == '\0') {
            send_err_json(srv, idx, "BAD_MSG", "missing version", &insp);
            return;
        }
        bool switched = false;
        ShLobbyErr err = sh_lobby_propose_version(srv->lobby, c->session_idx, ver_s, now_ms, &switched);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "propose version failed", &insp);
            return;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (s && s->room_idx >= 0) {
            broadcast_room_state(srv, s->room_idx, now_ms);
        }
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.versionVote ---- */
    if (type_eq(&insp, "room.versionVote")) {
        int64_t vid = 0;
        bool agree = false;
        if (!js_get_i64(payload, payload_len, "voteId", &vid) || vid <= 0 ||
            !js_get_bool(payload, payload_len, "agree", &agree)) {
            send_err_json(srv, idx, "BAD_MSG", "missing voteId or agree", &insp);
            return;
        }
        bool switched = false, declined = false;
        ShLobbyErr err = sh_lobby_version_vote(
            srv->lobby, c->session_idx, (uint32_t)vid, agree, now_ms, &switched, &declined);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "version vote failed", &insp);
            return;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (s && s->room_idx >= 0) {
            broadcast_room_state(srv, s->room_idx, now_ms);
            if (declined) {
                char dec_n[256];
                char esc_dn[128];
                json_escape_str(esc_dn, sizeof(esc_dn), s->name);
                int dn = snprintf(dec_n, sizeof(dec_n),
                                  "{\"t\":\"m.toast\",\"text\":\"%s\xe6\x8b\x92\xe7\xbb\x9d\xe4\xba\x86\xe5\x88\x87\xe6\x8d\xa2\xe7\x89\x88\xe6\x9c\xac\",\"kind\":\"warn\"}",
                                  esc_dn);
                if (dn > 0 && (size_t)dn < sizeof(dec_n)) {
                    broadcast_room_text(srv, s->room_idx, dec_n, (size_t)dn);
                }
            }
        }
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.cancelVersionVote ---- */
    if (type_eq(&insp, "room.cancelVersionVote")) {
        int64_t vid = 0;
        if (!js_get_i64(payload, payload_len, "voteId", &vid) || vid <= 0) {
            send_err_json(srv, idx, "BAD_MSG", "missing voteId", &insp);
            return;
        }
        ShLobbyErr err = sh_lobby_cancel_version_vote(srv->lobby, c->session_idx, (uint32_t)vid);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "cancel version vote failed", &insp);
            return;
        }
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (s && s->room_idx >= 0) {
            broadcast_room_state(srv, s->room_idx, now_ms);
            static const char can_n[] =
                "{\"t\":\"m.toast\",\"text\":\"\xe5\x88\x9b\xe5\xbb\xba\xe8\x80\x85\xe5\x8f\x96\xe6\xb6\x88\xe4\xba\x86\xe5\x88\x87\xe6\x8d\xa2\xe7\x89\x88\xe6\x9c\xac\xe6\x8a\x95\xe7\xa5\xa8\",\"kind\":\"info\"}";
            broadcast_room_text(srv, s->room_idx, can_n, sizeof(can_n) - 1u);
        }
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- p2p.signal / p2p.ready ---- */
    if (type_eq(&insp, "p2p.signal") || type_eq(&insp, "p2p.ready")) {
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (!s || s->room_idx < 0) {
            send_err_json(srv, idx, "NOT_IN_ROOM", "not in a room", &insp);
            return;
        }
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.spectate ---- */
    if (type_eq(&insp, "room.spectate")) {
        char code[8];
        ShLobbyErr err = SH_LOBBY_OK;
        if (js_get_string(payload, payload_len, "code", code, sizeof(code)) && strlen(code) == 4u) {
            for (int k = 0; k < 4; k++) code[k] = (char)toupper((unsigned char)code[k]);
            if (!sh_room_code_valid(code)) {
                send_err_json(srv, idx, "BAD_MSG", "invalid room code", &insp);
                return;
            }
            uint32_t skey = sh_room_code_pack(code);
            {
                int32_t tr_idx = sh_lobby_find_room_by_key(srv->lobby, skey);
                const ShRoom *tr = (tr_idx >= 0) ? sh_lobby_get_room(srv->lobby, tr_idx) : NULL;
                const ShSession *js = sh_lobby_get_session(srv->lobby, c->session_idx);
                if (tr && tr->capacity > SH_LOBBY_DEFAULT_CAPACITY && (!js || !js->supports_capacity)) {
                    send_err_json(srv, idx, "BAD_MSG", "playerCapacityVersion required", &insp);
                    return;
                }
            }
            err = sh_lobby_spectate(srv->lobby, c->session_idx, skey);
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
            const ShRoom *sr = sh_lobby_get_room(srv->lobby, s->room_idx);
            if (sr && sr->in_match && (uint32_t)s->room_idx < srv->room_match_cap) {
                ShRoomMatch *srm = &srv->room_matches[s->room_idx];
                if (srm->remote_match) {
                    srv_coord_send_spectator_bind(srv, idx, srm, now_ms);
                } else if (srm->lm != NULL) {
                    ShLiveMatch *slm = srm->lm;
                    int32_t init_ws = sh_live_match_resolve_follow_seat(slm, -1, -1);
                    if (init_ws < 0) init_ws = 0;
                    rm_spec_set_watch_seat(srm, c->session_idx, init_ws);
                    size_t plen = sh_live_match_emit_public_json(slm, now_ms, srv->json_tmp, srv->json_tmp_cap);
                    if (plen >= srv->json_tmp_cap && json_tmp_ensure(srv, plen + 1u)) {
                        plen = sh_live_match_emit_public_json(slm, now_ms, srv->json_tmp, srv->json_tmp_cap);
                    }
                    if (plen > 0u && plen < srv->json_tmp_cap) {
                        (void)sh_server_send_text(srv, c->conn_id, srv->json_tmp, plen, false);
                    }
                    srv_send_watch_snapshot(srv, c->conn_id, slm, init_ws, slm->phase == SH_PHASE_UNITE, true);
                }
            }
        }
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    /* ---- room.start ---- */
    if (type_eq(&insp, "room.start")) {
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (!s || s->room_idx < 0) {
            send_err_json(srv, idx, "NOT_IN_ROOM", "not in a room", &insp);
            return;
        }
        int32_t room_idx = s->room_idx;
        const ShRoom *r = sh_lobby_get_room(srv->lobby, room_idx);
        if (!r) {
            send_err_json(srv, idx, "ROOM_NOT_FOUND", "room not found", &insp);
            return;
        }
        if (r->host_session_idx != c->session_idx) {
            send_err_json(srv, idx, "NOT_HOST", "only host can start match", &insp);
            return;
        }
        if (r->in_match ||
            ((uint32_t)room_idx < srv->room_match_cap && srv->room_matches[room_idx].lm != NULL)) {
            send_err_json(srv, idx, "ROOM_STARTED", "room already in match", &insp);
            return;
        }
        if (r->version_vote_active) {
            send_err_json(srv, idx, "VERSION_VOTE", "version vote in progress", &insp);
            return;
        }
        for (uint8_t i = 0; i < r->capacity; i++) {
            const ShSeat *st = &r->seats[i];
            if (!st->occupied || st->is_bot || st->left) continue;
            if (st->session_idx != r->host_session_idx && (!st->connected || !st->ready)) {
                send_err_json(srv, idx, "NOT_READY", "not all players are ready", &insp);
                return;
            }
        }
        if (!room_match_ensure(srv, room_idx)) {
            send_err_json(srv, idx, "INTERNAL", "match table oom", &insp);
            return;
        }

        uint32_t player_ids[SH_MAX_PLAYER_CAPACITY];
        uint8_t is_bot_flags[SH_MAX_PLAYER_CAPACITY];
        int32_t seat_sessions[SH_MAX_PLAYER_CAPACITY];
        int32_t num_players = 0;

        for (uint8_t i = 0; i < r->capacity && num_players < SH_MAX_PLAYER_CAPACITY; i++) {
            const ShSeat *st = &r->seats[i];
            if (!st->occupied || st->left) continue;
            if (st->is_bot) {
                is_bot_flags[num_players] = 1u;
                seat_sessions[num_players] = -1;
                player_ids[num_players] = 100000u + (uint32_t)num_players + 1u;
            } else {
                is_bot_flags[num_players] = 0u;
                seat_sessions[num_players] = st->session_idx;
                const ShSession *ms = sh_lobby_get_session(srv->lobby, st->session_idx);
                player_ids[num_players] = (ms && ms->session_id > 0u)
                                              ? ms->session_id
                                              : (uint32_t)(num_players + 1);
            }
            num_players++;
        }
        if (num_players < 1) {
            send_err_json(srv, idx, "BAD_MSG", "room has no active seats", &insp);
            return;
        }

        ShLobbyErr lerr = sh_lobby_start_match(srv->lobby, room_idx, now_ms);
        if (lerr != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(lerr), "room start failed", &insp);
            return;
        }

        /* Cluster coordinator dispatch: offload live match to least-loaded healthy game-node */
        if (srv->cfg.role == SH_ROLE_COORDINATOR && srv->game_node_count > 0u && srv->has_cluster_auth) {
            uint32_t remote_mid = ++srv->next_match_id;
            if (srv_coord_dispatch_remote_match(srv, room_idx, r, seat_sessions, num_players, remote_mid, now_ms)) {
                ShRoomMatch *rm = &srv->room_matches[room_idx];
                const ShClusterNode *gn = &srv->game_nodes[rm->remote_node_idx];
                broadcast_room_state(srv, room_idx, now_ms);
                send_ok_json(srv, idx, remote_mid, &insp);
                for (int32_t ms = 0; ms < num_players; ms++) {
                    int32_t ss = seat_sessions[ms];
                    if (ss >= 0 && (uint32_t)ss < srv->session_map_cap && rm->remote_tickets[ms][0]) {
                        int32_t cidx = srv->session_to_conn[ss];
                        if (cidx >= 0 && srv->conns[cidx].active) {
                            srv_coord_send_bind_to_conn(srv, cidx, gn, remote_mid, ms, rm->remote_tickets[ms]);
                        }
                    }
                }
                /* Also bind any spectators already in the room to the game-node */
                {
                    uint32_t spc = 0u;
                    const ShSpectator *sps = sh_lobby_room_spectators(r, &spc);
                    for (uint32_t si = 0u; si < spc; si++) {
                        int32_t ss = sps[si].session_idx;
                        if (ss >= 0 && (uint32_t)ss < srv->session_map_cap) {
                            int32_t cidx = srv->session_to_conn[ss];
                            if (cidx >= 0 && srv->conns[cidx].active) {
                                srv_coord_send_spectator_bind(srv, cidx, rm, now_ms);
                            }
                        }
                    }
                }
                return;
            }
        }

        ShLiveMatchConfig lcfg;
        sh_live_match_config_default(&lcfg);
        lcfg.match_id = ++srv->next_match_id;
        uint32_t seed = (uint32_t)((uint64_t)now_ms ^
                                   ((uint64_t)lcfg.match_id * UINT64_C(2654435761)) ^
                                   ((uint64_t)r->code_key * UINT64_C(2246822519)));
        lcfg.seed = seed ? seed : 1u;
        lcfg.num_players = num_players;
        lcfg.player_ids = player_ids;
        lcfg.is_bot_flags = is_bot_flags;
        lcfg.battle_pool = srv->battle_pool;
        lcfg.state_delta = srv->delta;
        srv_apply_version_to_lcfg(srv, &lcfg, r->version_str, lcfg.match_id);
        lcfg.ai_picks_last = (r->ai_picks_last != 0u);
        lcfg.is_test = (r->test != 0u) || ((r->exp_flags & SH_EXP_CONSOLE) != 0u);
        lcfg.exp_flags = r->exp_flags;
        lcfg.room_capacity = r->capacity;
        lcfg.enemy_hp_mul_x100 = r->enemy_hp_mul_x100;
        lcfg.enemy_atk_mul_x100 = r->enemy_atk_mul_x100;
        lcfg.enemy_hp_plan_len = r->enemy_hp_plan_len;
        if (r->enemy_hp_plan_len > 0u) {
            memcpy(lcfg.enemy_hp_plan, r->enemy_hp_plan,
                   (size_t)r->enemy_hp_plan_len * sizeof(ShEnemyHpSeg));
        }
        const char *seat_lo[SH_MAX_PLAYER_CAPACITY] = {0};
        const char *seat_ops[SH_MAX_PLAYER_CAPACITY] = {0};
        const char *seat_no[SH_MAX_PLAYER_CAPACITY] = {0};
        const char *seat_diy[SH_MAX_PLAYER_CAPACITY] = {0};
        const char *seat_sk[SH_MAX_PLAYER_CAPACITY] = {0};
        const char *seat_bb[SH_MAX_PLAYER_CAPACITY] = {0};
        {
            int32_t mp = 0;
            for (uint8_t si = 0; si < r->capacity && mp < num_players; si++) {
                const ShSeat *st = &r->seats[si];
                if (!st->occupied || st->left) continue;
                if (!st->is_bot) {
                    seat_lo[mp]  = st->loadout_json;
                    seat_ops[mp] = st->ops_json;
                    seat_no[mp]  = st->not_owned_json;
                    seat_diy[mp] = st->diy_json;
                    seat_sk[mp]  = st->skins_json;
                } else if (st->band_id[0] != '\0') {
                    seat_bb[mp]  = st->band_id;
                }
                mp++;
            }
        }
        lcfg.seat_loadout_json   = seat_lo;
        lcfg.seat_ops_json       = seat_ops;
        lcfg.seat_not_owned_json = seat_no;
        lcfg.seat_diy_json       = seat_diy;
        lcfg.seat_skins_json     = seat_sk;
        lcfg.seat_bot_bands      = seat_bb;
        lcfg.opkit_registry = srv->opkit_registry;
        lcfg.start_ms = now_ms;
        lcfg.difficulty = diff_to_str(r->difficulty);
        lcfg.mode_id = (r->mode_id[0] != '\0')
                           ? r->mode_id
                           : sh_lobby_mode_id(r->mode, r->difficulty);
        /* Official round count by mode/version (mode_multi_funny & act1 single_funny = 14; act3 single has no hidden) */
        {
            const char *vs = r->version_str[0] ? r->version_str : SH_DEFAULT_VERSION_ID;
            bool is_act1 = (strncmp(vs, "act1autochess", 13u) == 0);
            bool is_act3 = (strncmp(vs, "act3autochess", 13u) == 0);
            if (r->difficulty == SH_DIFF_FUNNY && r->mode == SH_ROOM_SOLO && !is_act1) {
                lcfg.max_rounds = 9;
            } else {
                lcfg.max_rounds = 14;
            }
            lcfg.boss_round = lcfg.max_rounds;
            if (r->difficulty == SH_DIFF_FUNNY || (is_act3 && r->mode == SH_ROOM_SOLO)) {
                lcfg.hidden_round = 0;
            } else {
                lcfg.hidden_round = lcfg.max_rounds + 1;
            }
        }
        if (r->mode == SH_ROOM_SOLO && r->solo_unlimited) {
            lcfg.prep_ms = 86400000;
        } else if (srv->cfg.timer_scale > 0.0 && srv->cfg.timer_scale != 1.0) {
            double sc = srv->cfg.timer_scale;
            int64_t ic = (int64_t)((double)lcfg.info_check_ms * sc);
            int64_t bd = (int64_t)((double)lcfg.band_draft_ms * sc);
            int64_t cc = (int64_t)((double)lcfg.custom_check_ms * sc);
            int64_t sd = (int64_t)((double)lcfg.sp_draft_ms * sc);
            int64_t pr = (int64_t)((double)lcfg.prep_ms * sc);
            lcfg.info_check_ms   = (ic >= 100) ? ic : 100;
            lcfg.band_draft_ms   = (bd >= 200) ? bd : 200;
            lcfg.custom_check_ms = (cc >= 200) ? cc : 200;
            lcfg.sp_draft_ms     = (sd >= 200) ? sd : 200;
            lcfg.prep_ms         = (pr >= 300) ? pr : 300;
        }

        int64_t opt_v = 0;
        if (js_get_i64(payload, payload_len, "maxRounds", &opt_v) && opt_v >= 1 && opt_v <= 20) {
            lcfg.max_rounds = (int32_t)opt_v;
            lcfg.boss_round = (int32_t)opt_v;
        }
        if (js_get_i64(payload, payload_len, "bossRound", &opt_v) && opt_v >= 0 && opt_v <= lcfg.max_rounds) {
            lcfg.boss_round = (int32_t)opt_v;
        }
        if (js_get_i64(payload, payload_len, "resultMs", &opt_v) && opt_v >= 50 && opt_v <= 60000) {
            lcfg.result_ms = opt_v;
        }

        ShLiveMatch *lm = sh_live_match_create(&lcfg);
        if (!lm) {
            (void)sh_lobby_end_match(srv->lobby, room_idx, now_ms);
            send_err_json(srv, idx, "INTERNAL", "live match init failed", &insp);
            return;
        }

        ShRoomMatch *rm = &srv->room_matches[room_idx];
        memset(rm, 0, sizeof(*rm));
        rm->lm = lm;
        rm->seat_count = num_players;
        rm->room_idx = room_idx;
        rm->last_cp_phase = SH_PHASE_ENDED;
        rm->last_cp_round = -1;
        for (int32_t ms = 0; ms < num_players; ms++) {
            rm->seat_sessions[ms] = seat_sessions[ms];
            int32_t sidx = seat_sessions[ms];
            if (sidx >= 0) {
                const ShSession *ps = sh_lobby_get_session(srv->lobby, sidx);
                if (ps) sh_live_match_set_player_identity(lm, ms, ps->player_id, ps->name);
            } else {
                /* Populate bot identity from the ms-th occupied room seat (handles empty seat gaps cleanly!) */
                int32_t occ_idx = 0;
                for (uint8_t rs = 0; rs < r->capacity && rs < SH_LOBBY_MAX_SEATS; rs++) {
                    if (!r->seats[rs].occupied) continue;
                    if (occ_idx == ms) {
                        if (r->seats[rs].is_bot) {
                            sh_live_match_set_player_identity(lm, ms, r->seats[rs].player_id, r->seats[rs].name);
                        }
                        break;
                    }
                    occ_idx++;
                }
            }
            if (sidx >= 0 && (uint32_t)sidx < srv->session_map_cap) {
                int32_t cidx = srv->session_to_conn[sidx];
                if (cidx >= 0 && srv->conns[cidx].active) {
                    sh_live_match_bind_socket(lm, ms, srv->conns[cidx].conn_id);
                }
            }
        }
        srv->active_matches++;

        broadcast_room_state(srv, room_idx, now_ms);
        send_ok_json(srv, idx, lcfg.match_id, &insp);
        flush_match_dirty(srv, rm, now_ms);
        return;
    }

    /* ---- Live match g.* commands (pass EVERY g.* directly to sh_live_match_handle_json) ---- */
    if (insp.type_len >= 2u && insp.type_ptr[0] == 'g' && insp.type_ptr[1] == '.') {
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (!s || s->room_idx < 0) {
            send_err_json(srv, idx, "NOT_IN_ROOM", "not in a room", &insp);
            return;
        }
        int32_t room_idx = s->room_idx;
        if ((uint32_t)room_idx >= srv->room_match_cap || !srv->room_matches[room_idx].lm) {
            send_err_json(srv, idx, "WRONG_PHASE", "no active match in room", &insp);
            return;
        }
        ShRoomMatch *rm = &srv->room_matches[room_idx];
        int32_t seat = room_match_find_seat(rm, c->session_idx);
        if (seat < 0) {
            if (type_eq(&insp, "g.leave")) {
                if (srv->cfg.role == SH_ROLE_GAME_NODE) {
                    int32_t old_s = c->session_idx;
                    c->session_idx = -1;
                    c->session_id = 0u;
                    if (old_s >= 0 && (uint32_t)old_s < srv->session_map_cap) srv->session_to_conn[old_s] = -1;
                    if (old_s >= 0) sh_lobby_unregister_session(srv->lobby, old_s, now_ms);
                } else {
                    int32_t prev_r = s->room_idx;
                    bool rdisp = false;
                    (void)sh_lobby_leave_room(srv->lobby, c->session_idx, now_ms, &rdisp);
                    if (prev_r >= 0 && !rdisp) broadcast_room_state(srv, prev_r, now_ms);
                }
                send_ok_json(srv, idx, 0u, &insp);
                if (srv->cfg.role == SH_ROLE_GAME_NODE) {
                    static const char unbind_msg[] = "{\"t\":\"_cluster.unbind\"}";
                    (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT,
                                             (const uint8_t *)unbind_msg, sizeof(unbind_msg) - 1u, false);
                    c->close_after_tx = true;
                }
                return;
            }
            if (type_eq(&insp, "g.watch")) {
                char fid_s[64] = "";
                char pid_s[SH_PLAYER_ID_MAX] = "";
                (void)js_get_string(payload, payload_len, "fieldId", fid_s, sizeof(fid_s));
                (void)js_get_string(payload, payload_len, "playerId", pid_s, sizeof(pid_s));
                bool is_n_fid = (fid_s[0] == 'n' && fid_s[1] == ':');
                bool is_unite_fid = false;
                int32_t ws = -1;
                if (rm->lm) {
                    ws = sh_live_match_resolve_field_seat(rm->lm, fid_s, pid_s, &is_unite_fid);
                    if (ws < 0) {
                        int64_t s64 = -1;
                        if (js_get_i64(payload, payload_len, "seat", &s64) ||
                            js_get_i64(payload, payload_len, "targetSeat", &s64)) {
                            ws = (int32_t)s64;
                        }
                    }
                    if (is_n_fid) {
                        if (sh_phase_is_combat(rm->lm->phase)) {
                            if (rm->lm->phase != SH_PHASE_COMBAT || ws < 0 || ws >= rm->lm->match.num_players ||
                                rm->lm->battles[ws] == NULL) {
                                send_err_json(srv, idx, "BAD_TARGET", "invalid combat field target", &insp);
                                return;
                            }
                        } else if (ws < 0 || ws >= rm->lm->match.num_players ||
                                   rm->lm->match.players[ws].eliminated || rm->lm->seats[ws].left) {
                            send_err_json(srv, idx, "BAD_TARGET", "invalid prep scout target", &insp);
                            return;
                        }
                    }
                    if (ws >= 0 && ws < rm->lm->match.num_players) {
                        if (!is_unite_fid) rm_spec_set_watch_seat(rm, c->session_idx, ws);
                        srv_send_watch_snapshot(srv, c->conn_id, rm->lm, ws,
                                                is_unite_fid || rm->lm->phase == SH_PHASE_UNITE, true);
                    }
                }
                send_ok_json(srv, idx, 0u, &insp);
                return;
            }
            send_err_json(srv, idx, "SPECTATOR", "spectators cannot send game commands", &insp);
            return;
        }

        if (type_eq(&insp, "g.test")) {
            const ShRoom *tr = sh_lobby_get_room(srv->lobby, room_idx);
            bool allow_test = (tr && (tr->test || (tr->exp_flags & SH_EXP_CONSOLE) != 0u));
            if (!allow_test) {
                send_err_json(srv, idx, "BAD_TARGET", "not a test room", &insp);
                return;
            }
            char cmd_s[32] = "";
            if (!js_get_string(payload, payload_len, "cmd", cmd_s, sizeof(cmd_s)) || !cmd_s[0]) {
                send_err_json(srv, idx, "BAD_MSG", "missing cmd", &insp);
                return;
            }
            const uint8_t *av = payload;
            size_t al = payload_len;
            const uint8_t *args_v = NULL; size_t args_l = 0u;
            if (js_find_field(payload, payload_len, "args", &args_v, &args_l) && args_l >= 2u && args_v[0] == '{') {
                av = args_v; al = args_l;
            }
            char arg_str[64] = "";
            if (!js_get_string(av, al, "id", arg_str, sizeof(arg_str))) {
                if (!js_get_string(av, al, "enemyKey", arg_str, sizeof(arg_str))) {
                    (void)js_get_string(av, al, "name", arg_str, sizeof(arg_str));
                }
            }
            int64_t arg_int = 0;
            bool has_int = js_get_i64(av, al, "amount", &arg_int) ||
                           js_get_i64(av, al, "value", &arg_int) ||
                           js_get_i64(av, al, "layers", &arg_int) ||
                           js_get_i64(av, al, "count", &arg_int) ||
                           js_get_i64(av, al, "round", &arg_int);
            bool arg_bool = false;
            bool has_bool = js_get_bool(av, al, "on", &arg_bool);
            char args_raw[192] = "{}";
            if (args_v && args_l >= 2u && args_v[0] == '{' && args_l < sizeof(args_raw)) {
                memcpy(args_raw, args_v, args_l);
                args_raw[args_l] = '\0';
            }
            ShLiveErr terr = sh_live_match_apply_test_cmd_ex(rm->lm, seat, cmd_s, arg_str,
                                                             arg_int, has_int, arg_bool, has_bool,
                                                             args_raw, now_ms);
            if (terr != SH_LIVE_OK) {
                flush_match_dirty(srv, rm, now_ms);
                send_err_json(srv, idx, live_err_code(terr), "test command rejected", &insp);
                return;
            }
            send_ok_json(srv, idx, 0u, &insp);
            flush_match_dirty(srv, rm, now_ms);
            if (rm->lm && (rm->lm->phase == SH_PHASE_ENDED ||
                           (rm->lm->phase == SH_PHASE_RESULT && rm->lm->result_emitted))) {
                room_match_finish(srv, room_idx, now_ms);
            }
            return;
        }

        ShLiveErr gerr = dispatch_game_json(rm->lm, seat, &insp, payload, payload_len, now_ms);
        if (gerr == SH_LIVE_ERR_BAD_CMD &&
            (type_eq(&insp, "g.bandFocus") || type_eq(&insp, "g.bandHold") ||
             type_eq(&insp, "g.bandCancel") || type_eq(&insp, "g.bandSkip") ||
             type_eq(&insp, "g.emote") || type_eq(&insp, "g.diyBring") ||
             type_eq(&insp, "g.bondPlan"))) {
            send_ok_json(srv, idx, 0u, &insp);
            return;
        }
        if (gerr != SH_LIVE_OK) {
            send_err_json(srv, idx, live_err_code(gerr), "game command rejected", &insp);
            return;
        }

        send_ok_json(srv, idx, 0u, &insp);
        flush_match_dirty(srv, rm, now_ms);
        srv_persist_match_checkpoint(srv, rm);
        if (type_eq(&insp, "g.watch") && rm->lm) {
            int32_t ws = rm->lm->seats[seat].watch_seat;
            if (ws >= 0 && ws < rm->lm->match.num_players) {
                char fid_chk[32] = "";
                (void)js_get_string(payload, payload_len, "fieldId", fid_chk, sizeof(fid_chk));
                bool is_u = (strcmp(fid_chk, "u") == 0) || (rm->lm->phase == SH_PHASE_UNITE);
                srv_send_watch_snapshot(srv, c->conn_id, rm->lm, ws, is_u, ws != seat);
            }
        }
        if (rm->lm && (rm->lm->phase == SH_PHASE_ENDED ||
                       (rm->lm->phase == SH_PHASE_RESULT && rm->lm->result_emitted))) {
            room_match_finish(srv, room_idx, now_ms);
        }
        if (type_eq(&insp, "g.leave")) {
            if (srv->cfg.role == SH_ROLE_GAME_NODE && c->active) {
                static const char unbind_msg[] = "{\"t\":\"_cluster.unbind\"}";
                (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT,
                                         (const uint8_t *)unbind_msg, sizeof(unbind_msg) - 1u, false);
                c->close_after_tx = true;
            } else if (srv->cfg.role == SH_ROLE_STANDALONE && c->session_idx >= 0) {
                int32_t prev_r = room_idx;
                bool rdisp = false;
                (void)sh_lobby_leave_room(srv->lobby, c->session_idx, now_ms, &rdisp);
                if (prev_r >= 0 && !rdisp) broadcast_room_state(srv, prev_r, now_ms);
            }
        }
        return;
    }

    /* ---- queue.join ---- */
    if (type_eq(&insp, "queue.join")) {
        const ShSession *s = sh_lobby_get_session(srv->lobby, c->session_idx);
        if (!s) {
            send_err_json(srv, idx, "ROOM_NOT_FOUND", "session not found", &insp);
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
        } else {
            req.version_hash = srv_fnv1a_32(SH_LOBBY_DEFAULT_VERSION, strlen(SH_LOBBY_DEFAULT_VERSION));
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
        if (req.rules_mask == 0u) req.rules_mask = SH_RULE_WILDCARD_MASK;

        const uint8_t *exp_v = NULL;
        size_t exp_vl = 0u;
        if (js_find_field(payload, payload_len, "experimental", &exp_v, &exp_vl) &&
            exp_vl >= 2u && exp_v[0] == '{') {
            if (!parse_experimental_obj(exp_v, exp_vl, &req.exp_flags, NULL,
                                        &req.enemy_hp_mul_x100, &req.enemy_atk_mul_x100,
                                        req.enemy_hp_plan, &req.enemy_hp_plan_len)) {
                send_err_json(srv, idx, "BAD_MSG", "invalid matchmaking experimental options", &insp);
                return;
            }
        }

        if (s->room_idx >= 0) {
            if (s->is_spectator) {
                send_err_json(srv, idx, "SPECTATOR", "spectator cannot queue", &insp);
                return;
            }
            const ShRoom *r = sh_lobby_get_room(srv->lobby, s->room_idx);
            if (!r || r->host_session_idx != c->session_idx) {
                send_err_json(srv, idx, "NOT_HOST", "only host can queue room", &insp);
                return;
            }
            if (r->mode != SH_ROOM_COOP || r->in_match) {
                send_err_json(srv, idx, "WRONG_PHASE", "party matchmaking requires waiting coop room", &insp);
                return;
            }
            if (r->bot_count > 0u) {
                send_err_json(srv, idx, "BAD_MSG", "public matchmaking has no AI players", &insp);
                return;
            }
            for (uint8_t i = 0; i < r->capacity; i++) {
                if (r->seats[i].occupied && !r->seats[i].is_bot &&
                    r->seats[i].session_idx >= 0 && r->seats[i].session_idx != c->session_idx) {
                    if (!r->seats[i].connected || !r->seats[i].ready) {
                        send_err_json(srv, idx, "NOT_READY", "all players must be ready", &insp);
                        return;
                    }
                }
            }
            req.is_room_party = 1u;
            req.room_code_key = r->code_key;
            req.version_hash = r->version_hash;
            req.diffs[0] = r->difficulty;
            req.diff_count = 1u;
            req.caps[0] = r->capacity;
            req.cap_count = 1u;
            req.exp_flags = r->exp_flags;
            req.enemy_hp_mul_x100 = r->enemy_hp_mul_x100;
            req.enemy_atk_mul_x100 = r->enemy_atk_mul_x100;
            req.enemy_hp_plan_len = r->enemy_hp_plan_len;
            if (r->enemy_hp_plan_len > 0u) {
                memcpy(req.enemy_hp_plan, r->enemy_hp_plan,
                       (size_t)r->enemy_hp_plan_len * sizeof(ShEnemyHpSeg));
            }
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
            uint32_t max_pop = 0u;
            uint32_t pops[SH_DIFF_COUNT];
            for (uint8_t di = 0; di < p->diff_count && di < SH_DIFF_COUNT; di++) {
                pops[di] = sh_mm_waiting_population(
                    srv->mm, p->matchmaking_ver, p->version_hash, p->diffs[di], p->caps[0]);
                if (pops[di] > max_pop) max_pop = pops[di];
            }
            const char *diff_s = diff_to_str(p->diffs[0]);
            uint32_t req_seats = (p->caps[0] > 0u) ? p->caps[0] : 4u;
            char multi_frag[256];
            multi_frag[0] = '\0';
            if (p->diff_count > 1u) {
                size_t mp = 0u;
                mp += (size_t)snprintf(multi_frag + mp, sizeof(multi_frag) - mp, ",\"difficulties\":[");
                for (uint8_t di = 0; di < p->diff_count && di < SH_DIFF_COUNT; di++) {
                    mp += (size_t)snprintf(multi_frag + mp, sizeof(multi_frag) - mp, "%s\"%s\"",
                                           di ? "," : "", diff_to_str(p->diffs[di]));
                }
                mp += (size_t)snprintf(multi_frag + mp, sizeof(multi_frag) - mp, "],\"waitingCounts\":[");
                for (uint8_t di = 0; di < p->diff_count && di < SH_DIFF_COUNT; di++) {
                    mp += (size_t)snprintf(multi_frag + mp, sizeof(multi_frag) - mp, "%s%u",
                                           di ? "," : "", pops[di]);
                }
                (void)snprintf(multi_frag + mp, sizeof(multi_frag) - mp, "]");
            }
            char extras[768];
            mm_format_party_extras(p, true, extras, sizeof(extras));
            for (uint8_t mi = 0; mi < p->size; mi++) {
                int32_t msidx = sh_lobby_find_session_by_id(srv->lobby, p->member_session_ids[mi]);
                if (msidx < 0 || (uint32_t)msidx >= srv->session_map_cap) continue;
                int32_t mcidx = srv->session_to_conn[msidx];
                if (mcidx < 0 || !srv->conns[mcidx].active) continue;
                char qst[1536];
                int qn = snprintf(
                    qst, sizeof(qst),
                    "{\"t\":\"queue.state\",\"state\":\"queued\",\"ticketId\":\"t%u\","
                    "\"partyId\":%u,\"difficulty\":\"%s\",\"required\":%u,"
                    "\"waitingCount\":%u,\"partySize\":%u,"
                    "\"deadline\":%lld,\"expiresAt\":%lld%s%s}",
                    p->member_ticket_ids[mi], p->party_id, diff_s, req_seats,
                    max_pop, (unsigned)p->size,
                    (long long)p->expires_at_ms, (long long)p->expires_at_ms, multi_frag, extras);
                if (qn > 0 && (size_t)qn < sizeof(qst)) {
                    (void)conn_send_ws_frame(srv, mcidx, SH_WS_OP_TEXT, (const uint8_t *)qst, (size_t)qn, false);
                }
                char resp[256];
                int n = snprintf(
                    resp, sizeof(resp),
                    "{\"t\":\"queue.joined\",\"partyId\":%u,\"ticketId\":%u,\"waiting\":%u,\"expiresAt\":%lld}",
                    p->party_id, p->member_ticket_ids[mi], max_pop, (long long)p->expires_at_ms);
                if (n > 0 && (size_t)n < sizeof(resp)) {
                    (void)conn_send_ws_frame(srv, mcidx, SH_WS_OP_TEXT, (const uint8_t *)resp, (size_t)n, false);
                }
            }
        }
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        if (p) srv_refresh_queued_peers(srv, p->party_id, mm_party_diff_mask(p));

        int32_t offers[16];
        uint32_t noffers = sh_mm_pump_pools(srv->mm, now_ms, offers, 16u);
        for (uint32_t i = 0; i < noffers; i++) {
            notify_mm_offer(srv, offers[i]);
        }
        return;
    }

    /* ---- queue.cancel ---- */
    if (type_eq(&insp, "queue.cancel")) {
        uint32_t tid = 0u;
        uint32_t cancel_dmask = 0u;
        {
            int32_t cpidx = sh_mm_find_party_by_session(srv->mm, c->session_id);
            const ShMmParty *cp = (cpidx >= 0) ? sh_mm_get_party(srv->mm, cpidx) : NULL;
            if (cp) cancel_dmask = mm_party_diff_mask(cp);
        }
        uint32_t party_sids[SH_LOBBY_MAX_SEATS];
        uint8_t party_sid_cnt = 0u;
        {
            int32_t pidx = sh_mm_find_party_by_session(srv->mm, c->session_id);
            const ShMmParty *p = (pidx >= 0) ? sh_mm_get_party(srv->mm, pidx) : NULL;
            if (p && p->active) {
                for (uint8_t mi = 0; mi < p->size && mi < SH_LOBBY_MAX_SEATS; mi++) {
                    party_sids[party_sid_cnt++] = p->member_session_ids[mi];
                }
            }
        }
        if (!js_get_id_u32(payload, payload_len, "ticketId", &tid)) {
            int32_t pidx = sh_mm_find_party_by_session(srv->mm, c->session_id);
            const ShMmParty *p = (pidx >= 0) ? sh_mm_get_party(srv->mm, pidx) : NULL;
            if (p) {
                for (uint8_t mi = 0; mi < p->size; mi++) {
                    if (p->member_session_ids[mi] == c->session_id) {
                        tid = p->member_ticket_ids[mi];
                        break;
                    }
                }
            }
        }
        ShLobbyErr err = sh_mm_cancel(srv->mm, c->session_id, tid, now_ms);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "queue cancel failed", &insp);
            return;
        }
        const char *qidle = "{\"t\":\"queue.state\",\"state\":\"idle\",\"ticketId\":null,\"required\":4,\"reason\":\"cancelled\"}";
        const char *msg = "{\"t\":\"queue.cancelled\",\"reason\":\"cancelled\"}";
        if (party_sid_cnt > 0u) {
            for (uint8_t mi = 0u; mi < party_sid_cnt; mi++) {
                int32_t msidx = sh_lobby_find_session_by_id(srv->lobby, party_sids[mi]);
                if (msidx < 0 || (uint32_t)msidx >= srv->session_map_cap) continue;
                int32_t mcidx = srv->session_to_conn[msidx];
                if (mcidx < 0 || !srv->conns[mcidx].active) continue;
                (void)conn_send_ws_frame(srv, mcidx, SH_WS_OP_TEXT, (const uint8_t *)qidle, strlen(qidle), false);
                (void)conn_send_ws_frame(srv, mcidx, SH_WS_OP_TEXT, (const uint8_t *)msg, strlen(msg), false);
            }
        } else {
            (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)qidle, strlen(qidle), false);
            (void)conn_send_ws_frame(srv, idx, SH_WS_OP_TEXT, (const uint8_t *)msg, strlen(msg), false);
        }
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        srv_refresh_queued_peers(srv, 0u, cancel_dmask);
        return;
    }

    /* ---- queue.accept ---- */
    if (type_eq(&insp, "queue.accept")) {
        uint32_t offer_id = 0u;
        uint32_t ticket_id = 0u;
        if (!js_get_id_u32(payload, payload_len, "offerId", &offer_id)) {
            send_err_json(srv, idx, "BAD_MSG", "missing offerId", &insp);
            return;
        }
        int32_t pidx = sh_mm_find_party_by_session(srv->mm, c->session_id);
        const ShMmParty *p = (pidx >= 0) ? sh_mm_get_party(srv->mm, pidx) : NULL;
        int32_t offer_idx = p ? p->offer_idx : -1;
        if (!js_get_id_u32(payload, payload_len, "ticketId", &ticket_id)) {
            if (p) {
                for (uint8_t mi = 0; mi < p->size; mi++) {
                    if (p->member_session_ids[mi] == c->session_id) {
                        ticket_id = p->member_ticket_ids[mi];
                        break;
                    }
                }
            }
        }

        bool all_accepted = false;
        ShLobbyErr err = sh_mm_accept(
            srv->mm, c->session_id, ticket_id, offer_id, now_ms, &all_accepted);
        if (err != SH_LOBBY_OK) {
            send_err_json(srv, idx, lobby_err_code(err), "queue accept failed", &insp);
            return;
        }

        if (offer_idx >= 0) {
            notify_mm_offer_state(srv, offer_idx, false);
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
                uint32_t member_tids[SH_LOBBY_MAX_SEATS];
                uint32_t total = 0u;
                uint8_t off_diff = off->difficulty;
                uint8_t off_req = off->required;
                uint32_t off_id_u = off->offer_id;
                for (uint8_t pi = 0; pi < off->party_count; pi++) {
                    const ShMmParty *op = sh_mm_get_party(srv->mm, off->party_idxs[pi]);
                    if (!op) continue;
                    for (uint8_t mi = 0; mi < op->size && total < SH_LOBBY_MAX_SEATS; mi++) {
                        int32_t msidx = sh_lobby_find_session_by_id(srv->lobby, op->member_session_ids[mi]);
                        if (msidx >= 0) {
                            member_sidxs[total] = msidx;
                            member_tids[total] = op->member_ticket_ids[mi];
                            total++;
                        }
                    }
                }
                ShLobbyRoomCreateOpts opts;
                memset(&opts, 0, sizeof(opts));
                opts.mode = SH_ROOM_COOP;
                opts.difficulty = off_diff;
                opts.source = SH_SRC_MATCHMAKING;
                opts.capacity = off_req;
                opts.exp_flags = off->exp_flags;
                opts.enemy_hp_mul_x100 = off->enemy_hp_mul_x100;
                opts.enemy_atk_mul_x100 = off->enemy_atk_mul_x100;
                opts.enemy_hp_plan_len = off->enemy_hp_plan_len;
                if (off->enemy_hp_plan_len > 0u) {
                    memcpy(opts.enemy_hp_plan, off->enemy_hp_plan,
                           (size_t)off->enemy_hp_plan_len * sizeof(ShEnemyHpSeg));
                }
                opts.version_hash = off->version_hash;
                static const char *const kOfficialVerIds[] = {
                    "act1autochess", "act1autochess@V1_1",
                    "act2autochess", "act2autochess@V2_1",
                    "act3autochess@V3_1"
                };
                for (size_t vi = 0u; vi < sizeof(kOfficialVerIds) / sizeof(kOfficialVerIds[0]); vi++) {
                    const char *vid = kOfficialVerIds[vi];
                    if (srv_fnv1a_32(vid, strlen(vid)) == off->version_hash) {
                        opts.version_str = vid;
                        break;
                    }
                }
                char off_exp_j[512];
                sh_lobby_format_experimental_json(
                    off->exp_flags, SH_ROOM_COOP, off_req,
                    off->enemy_hp_mul_x100, off->enemy_atk_mul_x100,
                    off->enemy_hp_plan, off->enemy_hp_plan_len,
                    off_exp_j, sizeof(off_exp_j));

                ShLobbyErr cerr = SH_LOBBY_OK;
                int32_t room_idx = sh_lobby_create_matchmade_room(
                    srv->lobby, member_sidxs, total, &opts, now_ms, &cerr);
                (void)sh_mm_commit_offer(srv->mm, offer_idx);
                if (room_idx >= 0) {
                    broadcast_room_state(srv, room_idx, now_ms);
                    const ShRoom *mr = sh_lobby_get_room(srv->lobby, room_idx);
                    if (mr) {
                        for (uint32_t k = 0u; k < total; k++) {
                            int32_t msidx = member_sidxs[k];
                            if (msidx < 0 || (uint32_t)msidx >= srv->session_map_cap) continue;
                            int32_t mcidx = srv->session_to_conn[msidx];
                            if (mcidx < 0 || !srv->conns[mcidx].active) continue;
                            char mmsg[896];
                            int mn = snprintf(
                                mmsg, sizeof(mmsg),
                                "{\"t\":\"queue.state\",\"state\":\"matched\",\"ticketId\":\"t%u\","
                                "\"offerId\":\"o%u\",\"difficulty\":\"%s\",\"required\":%u,\"code\":\"%s\",\"experimental\":%s}",
                                member_tids[k], off_id_u, diff_to_str(off_diff), (unsigned)off_req, mr->code, off_exp_j);
                            if (mn > 0 && (size_t)mn < sizeof(mmsg)) {
                                (void)conn_send_ws_frame(srv, mcidx, SH_WS_OP_TEXT, (const uint8_t *)mmsg, (size_t)mn, false);
                            }
                        }
                    }
                }
            }
        }
        if (insp.has_rid) send_ok_json(srv, idx, 0u, &insp);
        return;
    }

    send_err_json(srv, idx, "BAD_MSG", "unknown message type", &insp);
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
 * Part 5.5: Multi-Node Cluster Link, Ingress Relay & Game-Node Dispatch
 * ========================================================================= */

static int32_t srv_find_virtual_conn(ShServer *srv, int32_t link_idx, uint32_t remote_id) {
    if (!srv || link_idx < 0 || remote_id == 0u) return -1;
    for (uint32_t i = 0u; i < srv->max_conns; i++) {
        const ShConn *c = &srv->conns[i];
        if (c->active && c->is_virtual &&
            c->link_parent_idx == link_idx && c->link_remote_id == remote_id) {
            return (int32_t)i;
        }
    }
    return -1;
}

static int32_t srv_alloc_virtual_conn(
    ShServer *srv, int32_t link_idx, uint32_t remote_id,
    const char *ip, size_t ip_len,
    const char *id_tok, size_t id_len, int64_t now_ms)
{
    if (!srv || srv->conn_free_top == 0u || link_idx < 0 || remote_id == 0u) return -1;
    int32_t existing = srv_find_virtual_conn(srv, link_idx, remote_id);
    if (existing >= 0) {
        srv->conns[existing].link_parent_idx = -1;
        conn_close(srv, existing);
    }
    int32_t vidx = srv->conn_free[--srv->conn_free_top];
    ShConn *vc = &srv->conns[vidx];
    memset(vc, 0, sizeof(*vc));
    vc->fd = -1;
    vc->conn_id = (uint32_t)vidx + 1u;
    vc->state = SH_CONN_WS;
    vc->active = true;
    vc->alive = true;
    vc->is_virtual = true;
    vc->static_fd = -1;
    vc->hb_slice = -1;
    vc->hb_prev = -1;
    vc->hb_next = -1;
    vc->session_idx = -1;
    vc->link_parent_idx = link_idx;
    vc->link_remote_id = remote_id;
    vc->game_conn_idx = -1;
    vc->last_netq_ms = -1000000;
    if (ip && ip_len > 0u) {
        size_t cl = (ip_len < sizeof(vc->remote_ip) - 1u) ? ip_len : (sizeof(vc->remote_ip) - 1u);
        memcpy(vc->remote_ip, ip, cl);
        vc->remote_ip[cl] = '\0';
        struct in_addr ia;
        if (inet_pton(AF_INET, vc->remote_ip, &ia) == 1) {
            vc->addr_hash = srv_hash_u32(ia.s_addr);
        }
    }
    if (id_tok && id_len > 0u && id_len <= SH_IDENTITY_MAX_LEN) {
        char tmp_tok[SH_IDENTITY_MAX_LEN + 1u];
        memcpy(tmp_tok, id_tok, id_len);
        tmp_tok[id_len] = '\0';
        ShIdentity vid;
        if (sh_identity_verify(&srv->id_ring, tmp_tok, id_len, now_ms, &vid)) {
            vc->has_identity = true;
            memcpy(vc->identity_sub, vid.sub, 23u);
            snprintf(vc->identity_tok, sizeof(vc->identity_tok), "%s", tmp_tok);
        }
    }
    conn_rl_init(srv, vc, now_ms);
    srv->stats.active_conns++;
    srv->stats.ws_conns++;
    srv->stats.total_accepted++;
    return vidx;
}

static int32_t srv_adopt_client_ws_fd(
    ShServer *srv, int fd, uint8_t conn_state, int32_t parent_idx,
    const uint8_t *pipelined, size_t pipelined_len)
{
    if (!srv || fd < 0 || srv->conn_free_top == 0u || !fd_map_ensure(srv, fd)) {
        if (fd >= 0) close(fd);
        return -1;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int one = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    int32_t idx = srv->conn_free[--srv->conn_free_top];
    ShConn *c = &srv->conns[idx];
    memset(c, 0, sizeof(*c));
    c->fd = fd;
    c->conn_id = (uint32_t)idx + 1u;
    c->state = conn_state;
    c->active = true;
    c->alive = true;
    c->ws_is_client = true;
    c->static_fd = -1;
    c->hb_slice = -1;
    c->hb_prev = -1;
    c->hb_next = -1;
    c->session_idx = -1;
    c->link_parent_idx = parent_idx;
    c->game_conn_idx = -1;

    size_t rx_need = (pipelined_len > SH_SRV_RX_SLAB_BYTES) ? (pipelined_len + 4096u) : SH_SRV_RX_SLAB_BYTES;
    if (rx_need > SH_SRV_RX_SLAB_BYTES) {
        c->rx_buf = (uint8_t *)malloc(rx_need);
        c->rx_cap = c->rx_buf ? rx_need : 0u;
        c->rx_heap = true;
    } else {
        c->rx_buf = slab_alloc(&srv->rx_slab);
        c->rx_cap = c->rx_buf ? SH_SRV_RX_SLAB_BYTES : 0u;
    }
    c->tx_buf = slab_alloc(&srv->tx_slab);
    c->tx_cap = c->tx_buf ? SH_SRV_TX_SLAB_BYTES : 0u;

    if (!c->rx_buf || !c->tx_buf) {
        if (c->rx_buf) { if (c->rx_heap) free(c->rx_buf); else slab_free(&srv->rx_slab, c->rx_buf); }
        if (c->tx_buf) slab_free(&srv->tx_slab, c->tx_buf);
        c->rx_buf = NULL;
        c->tx_buf = NULL;
        c->active = false;
        c->fd = -1;
        srv->conn_free[srv->conn_free_top++] = idx;
        close(fd);
        return -1;
    }
    if (pipelined && pipelined_len > 0u) {
        memcpy(c->rx_buf, pipelined, pipelined_len);
        c->rx_len = pipelined_len;
    }

    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN | EPOLLRDHUP;
    ev.data.fd = fd;
    if (epoll_ctl(srv->epoll_fd, EPOLL_CTL_ADD, fd, &ev) != 0) {
        if (c->rx_heap) free(c->rx_buf); else slab_free(&srv->rx_slab, c->rx_buf);
        slab_free(&srv->tx_slab, c->tx_buf);
        c->rx_buf = NULL;
        c->tx_buf = NULL;
        c->active = false;
        c->fd = -1;
        srv->conn_free[srv->conn_free_top++] = idx;
        close(fd);
        return -1;
    }

    srv->fd_to_conn[fd] = idx;
    srv->stats.active_conns++;
    return idx;
}

static void srv_ingress_ensure_coord_link(ShServer *srv, int64_t now_ms) {
    if (!srv || srv->cfg.role != SH_ROLE_INGRESS) return;
    if (!srv->coord_host[0] || !srv->has_cluster_auth) return;

    if (srv->coord_link_idx >= 0) {
        ShConn *lc = &srv->conns[srv->coord_link_idx];
        if (lc->active && lc->state == SH_CONN_COORD_LINK) {
            if (now_ms - srv->last_coord_ping_ms >= 15000) {
                srv->last_coord_ping_ms = now_ms;
                uint8_t ts_b[8];
                uint64_t u = (uint64_t)now_ms;
                for (int b = 0; b < 8; b++) ts_b[b] = (uint8_t)((u >> ((7 - b) * 8)) & 0xFFu);
                (void)conn_send_ws_frame(srv, srv->coord_link_idx, SH_WS_OP_PING, ts_b, 8u, false);
            }
            return;
        }
        srv->coord_link_idx = -1;
    }

    if (now_ms - srv->last_coord_retry_ms < 1000) return;
    srv->last_coord_retry_ms = now_ms;

    ShClusterLink tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.fd = -1;
    ShClusterProxyStatus st = sh_cluster_link_connect(
        &tmp, srv->coord_host, srv->coord_port, &srv->coord_link_auth, 1500);
    if (st != SH_CPROXY_OK || tmp.fd < 0) {
        if (tmp.fd >= 0) sh_cluster_link_close(&tmp);
        return;
    }
    const uint8_t *piped = (tmp.rx_buf && tmp.rx_len > tmp.rx_pos) ? (tmp.rx_buf + tmp.rx_pos) : NULL;
    size_t piped_len = (tmp.rx_buf && tmp.rx_len > tmp.rx_pos) ? (tmp.rx_len - tmp.rx_pos) : 0u;
    int fd = tmp.fd;
    tmp.fd = -1;
    int32_t lidx = srv_adopt_client_ws_fd(srv, fd, SH_CONN_COORD_LINK, -1, piped, piped_len);
    free(tmp.rx_buf);
    if (lidx >= 0) {
        srv->coord_link_idx = lidx;
        srv->last_coord_ping_ms = now_ms;
        if (srv->conns[lidx].rx_len > 0u) {
            conn_process_ws(srv, lidx);
        }
    }
}

static void srv_ingress_handle_unbind(ShServer *srv, int32_t client_idx) {
    if (!srv || client_idx < 0 || (uint32_t)client_idx >= srv->max_conns) return;
    ShConn *cc = &srv->conns[client_idx];
    if (!cc->active || cc->game_conn_idx < 0) return;
    int32_t gidx = cc->game_conn_idx;
    cc->game_conn_idx = -1;
    if ((uint32_t)gidx < srv->max_conns && srv->conns[gidx].active) {
        srv->conns[gidx].link_parent_idx = -1;
        conn_send_ws_close(srv, gidx, 1000u, "match ended");
        conn_close(srv, gidx);
    }
}

static void srv_ingress_handle_bind(
    ShServer *srv, int32_t client_idx, const uint8_t *json, size_t json_len)
{
    if (!srv || client_idx < 0 || (uint32_t)client_idx >= srv->max_conns) return;
    ShConn *cc = &srv->conns[client_idx];
    if (!cc->active || cc->state != SH_CONN_WS) return;

    char host[SH_CPROXY_HOST_MAX] = "";
    int64_t port_v = 0;
    char ticket[SH_TICKET_MAX_BYTES + 1u] = "";
    if (!js_get_string(json, json_len, "host", host, sizeof(host)) || !host[0] ||
        !js_get_i64(json, json_len, "port", &port_v) || port_v <= 0 || port_v > 65535 ||
        !js_get_string(json, json_len, "ticket", ticket, sizeof(ticket)) || !ticket[0]) {
        return;
    }

    srv_ingress_handle_unbind(srv, client_idx);

    ShClusterGameConn gconn;
    memset(&gconn, 0, sizeof(gconn));
    gconn.fd = -1;
    ShClusterBindInfo binfo;
    memset(&binfo, 0, sizeof(binfo));
    ShClusterProxyStatus st = sh_cluster_game_connect_and_bind(
        &gconn, host, (uint16_t)port_v, ticket, 2500, &binfo);
    if (st != SH_CPROXY_OK || gconn.fd < 0) {
        fprintf(stderr, "[ingress] game bind %s:%lld failed: st=%d err=%s\n",
                host, (long long)port_v, (int)st, binfo.err_code);
        if (gconn.fd >= 0) sh_cluster_game_close(&gconn);
        return;
    }

    const uint8_t *piped = (gconn.rx_buf && gconn.rx_len > gconn.rx_pos) ? (gconn.rx_buf + gconn.rx_pos) : NULL;
    size_t piped_len = (gconn.rx_buf && gconn.rx_len > gconn.rx_pos) ? (gconn.rx_len - gconn.rx_pos) : 0u;
    int fd = gconn.fd;
    gconn.fd = -1;
    int32_t gidx = srv_adopt_client_ws_fd(srv, fd, SH_CONN_GAME_LINK, client_idx, piped, piped_len);
    free(gconn.rx_buf);
    if (gidx >= 0) {
        cc->game_conn_idx = gidx;
        if (srv->conns[gidx].rx_len > 0u) {
            conn_process_ws(srv, gidx);
        }
    }
}

static void srv_coord_send_bind_to_conn(
    ShServer *srv, int32_t cidx, const ShClusterNode *gn,
    uint32_t match_id, int32_t seat, const char *ticket)
{
    if (!srv || !gn || !ticket || !ticket[0]) return;
    if (cidx < 0 || (uint32_t)cidx >= srv->max_conns) return;
    ShConn *c = &srv->conns[cidx];
    if (!c->active || !c->is_virtual || c->link_parent_idx < 0) return;

    char msg[SH_TICKET_MAX_BYTES + 256u];
    int n = snprintf(msg, sizeof(msg),
                     "{\"t\":\"_cluster.bind\",\"nodeId\":\"%s\",\"host\":\"%s\","
                     "\"port\":%u,\"matchId\":%u,\"seat\":%d,\"ticket\":\"%s\"}",
                     gn->node_id, gn->host, (unsigned)gn->port, match_id, seat, ticket);
    if (n > 0 && (size_t)n < sizeof(msg)) {
        (void)conn_send_ws_frame(srv, cidx, SH_WS_OP_TEXT, (const uint8_t *)msg, (size_t)n, false);
    }
}

static void srv_coord_reissue_and_send_bind(
    ShServer *srv, int32_t cidx, const ShRoomMatch *rm,
    int32_t seat, int32_t sidx, int64_t now_ms)
{
    if (!srv || !rm || !rm->remote_match || !srv->has_cluster_auth) return;
    if (seat < 0 || seat >= SH_MAX_PLAYER_CAPACITY) return;
    if (rm->remote_node_idx < 0 || (uint32_t)rm->remote_node_idx >= srv->game_node_count) return;
    const ShClusterNode *gn = &srv->game_nodes[rm->remote_node_idx];
    const ShSession *ps = sh_lobby_get_session(srv->lobby, sidx);
    if (!ps) return;
    ShTicketClaims sc;
    memset(&sc, 0, sizeof(sc));
    snprintf(sc.session_id, sizeof(sc.session_id), "%s", ps->player_id);
    snprintf(sc.room_code, sizeof(sc.room_code), "%s", rm->remote_room_code);
    snprintf(sc.assignment_id, sizeof(sc.assignment_id), "asgn-%u-s%d", rm->remote_match_id, seat);
    snprintf(sc.node_id, sizeof(sc.node_id), "%s", gn->node_id);
    snprintf(sc.role, sizeof(sc.role), "player");
    snprintf(sc.build, sizeof(sc.build), "stronghold-c1");
    sc.protocol = 1;
    char fresh[SH_TICKET_MAX_BYTES + 1u];
    if (sh_ticket_sign(&srv->ticket_auth, &sc, now_ms, NULL, fresh, sizeof(fresh)) > 0u) {
        srv_coord_send_bind_to_conn(srv, cidx, gn, rm->remote_match_id, seat, fresh);
    }
}

static void srv_coord_send_spectator_bind(
    ShServer *srv, int32_t cidx, const ShRoomMatch *rm, int64_t now_ms)
{
    if (!srv || !rm || !rm->remote_match || !srv->has_cluster_auth) return;
    if (rm->remote_node_idx < 0 || (uint32_t)rm->remote_node_idx >= srv->game_node_count) return;
    const ShClusterNode *gn = &srv->game_nodes[rm->remote_node_idx];
    ShTicketClaims sc;
    memset(&sc, 0, sizeof(sc));
    snprintf(sc.session_id, sizeof(sc.session_id), "spectator");
    snprintf(sc.room_code, sizeof(sc.room_code), "%s", rm->remote_room_code);
    snprintf(sc.assignment_id, sizeof(sc.assignment_id), "spec-%u", rm->remote_match_id);
    snprintf(sc.node_id, sizeof(sc.node_id), "%s", gn->node_id);
    snprintf(sc.role, sizeof(sc.role), "spectator");
    snprintf(sc.build, sizeof(sc.build), "stronghold-c1");
    sc.protocol = 1;
    char fresh[SH_TICKET_MAX_BYTES + 1u];
    if (sh_ticket_sign(&srv->ticket_auth, &sc, now_ms, NULL, fresh, sizeof(fresh)) > 0u) {
        srv_coord_send_bind_to_conn(srv, cidx, gn, rm->remote_match_id, -1, fresh);
    }
}

static void srv_coord_send_unbind_to_conn(ShServer *srv, int32_t cidx, uint32_t match_id) {
    if (!srv || cidx < 0 || (uint32_t)cidx >= srv->max_conns) return;
    ShConn *c = &srv->conns[cidx];
    if (!c->active || !c->is_virtual || c->link_parent_idx < 0) return;
    char msg[128];
    int n = snprintf(msg, sizeof(msg), "{\"t\":\"_cluster.unbind\",\"matchId\":%u}", match_id);
    if (n > 0 && (size_t)n < sizeof(msg)) {
        (void)conn_send_ws_frame(srv, cidx, SH_WS_OP_TEXT, (const uint8_t *)msg, (size_t)n, false);
    }
}

static void srv_gamenode_notify_ended(ShServer *srv, const char *room_code, uint32_t match_id) {
    if (!srv || srv->cfg.role != SH_ROLE_GAME_NODE) return;
    if (!srv->coord_host[0] || !srv->has_cluster_auth) return;
    char req[256];
    int n = snprintf(req, sizeof(req),
                     "{\"method\":\"match.ended\",\"nodeId\":\"%s\",\"roomCode\":\"%s\",\"matchId\":%u}",
                     srv->node_id, room_code ? room_code : "", match_id);
    if (n <= 0 || (size_t)n >= sizeof(req)) return;
    char resp[256];
    ShClusterRpcResponse rresp;
    (void)sh_cluster_rpc_call(
        srv->coord_host, srv->coord_port, "/_cluster/rpc",
        &srv->coord_rpc_auth, req, (size_t)n, 1500, resp, sizeof(resp), &rresp);
}

static void srv_gamenode_notify_kicked(ShServer *srv, const char *room_code,
                                       uint32_t match_id, const char *player_id) {
    if (!srv || srv->cfg.role != SH_ROLE_GAME_NODE || !player_id || !player_id[0]) return;
    if (!srv->coord_host[0] || !srv->has_cluster_auth) return;
    char req[320];
    int n = snprintf(req, sizeof(req),
                     "{\"method\":\"match.kicked\",\"nodeId\":\"%s\",\"roomCode\":\"%s\",\"matchId\":%u,\"playerId\":\"%s\"}",
                     srv->node_id, room_code ? room_code : "", match_id, player_id);
    if (n <= 0 || (size_t)n >= sizeof(req)) return;
    char resp[256];
    ShClusterRpcResponse rresp;
    (void)sh_cluster_rpc_call(
        srv->coord_host, srv->coord_port, "/_cluster/rpc",
        &srv->coord_rpc_auth, req, (size_t)n, 1500, resp, sizeof(resp), &rresp);
}

static bool srv_coord_dispatch_remote_match(
    ShServer *srv, int32_t room_idx, const ShRoom *r,
    const int32_t *seat_sessions, int32_t num_players,
    uint32_t match_id, int64_t now_ms)
{
    if (!srv || srv->cfg.role != SH_ROLE_COORDINATOR ||
        srv->game_node_count == 0u || !srv->has_cluster_auth || !r) {
        return false;
    }

    /* Build JSON prepare payload for game-node (supports multi-seat, bots, version, modeId, settings) */
    size_t req_cap = 262144u;
    char *req = (char *)malloc(req_cap);
    if (!req) return false;
    size_t pos = 0u;
    const char *ver_s = r->version_str[0] ? r->version_str : SH_DEFAULT_VERSION_ID;
    const char *mid_s = r->mode_id[0] ? r->mode_id : sh_lobby_mode_id(r->mode, r->difficulty);
    char exp_j[512];
    sh_lobby_format_experimental_json(
        r->exp_flags, r->mode, r->capacity,
        r->enemy_hp_mul_x100, r->enemy_atk_mul_x100,
        r->enemy_hp_plan, r->enemy_hp_plan_len,
        exp_j, sizeof(exp_j));
    pos += (size_t)snprintf(
        req + pos, req_cap - pos,
        "{\"matchId\":%u,\"roomCode\":\"%s\",\"mode\":\"%s\",\"difficulty\":\"%s\","
        "\"modeId\":\"%s\",\"version\":\"%s\",\"test\":%s,\"expFlags\":%u,"
        "\"capacity\":%u,\"enemyHpMulX100\":%u,\"enemyAtkMulX100\":%u,\"experimental\":%s,"
        "\"aiPicksLast\":%s,\"soloUnlimited\":%s,\"timerScale\":%.4f,\"seats\":[",
        match_id, r->code,
        (r->mode == SH_ROOM_COOP) ? "coop" : "solo",
        diff_to_str(r->difficulty),
        mid_s,
        ver_s,
        r->test ? "true" : "false",
        (unsigned)r->exp_flags,
        (unsigned)r->capacity,
        (unsigned)r->enemy_hp_mul_x100,
        (unsigned)r->enemy_atk_mul_x100,
        exp_j,
        r->ai_picks_last ? "true" : "false",
        r->solo_unlimited ? "true" : "false",
        (srv->cfg.timer_scale > 0.0) ? srv->cfg.timer_scale : 1.0);

    int32_t emitted = 0;
    for (uint8_t si = 0u; si < r->capacity && emitted < num_players; si++) {
        const ShSeat *st = &r->seats[si];
        if (!st->occupied || st->left) continue;
        char pid_esc[SH_PLAYER_ID_MAX * 2u];
        char name_esc[SH_PLAYER_NAME_MAX * 2u];
        const char *pid_raw = st->player_id;
        const char *name_raw = st->name;
        if (!st->is_bot && st->session_idx >= 0) {
            const ShSession *ps = sh_lobby_get_session(srv->lobby, st->session_idx);
            if (ps) {
                if (ps->player_id[0]) pid_raw = ps->player_id;
                if (ps->name[0]) name_raw = ps->name;
            }
        }
        /* Escape simple quotes/backslashes */
        size_t pi = 0u;
        for (size_t k = 0; pid_raw[k] && pi + 2u < sizeof(pid_esc); k++) {
            if (pid_raw[k] == '"' || pid_raw[k] == '\\') pid_esc[pi++] = '\\';
            pid_esc[pi++] = pid_raw[k];
        }
        pid_esc[pi] = '\0';
        size_t ni = 0u;
        for (size_t k = 0; name_raw[k] && ni + 2u < sizeof(name_esc); k++) {
            if (name_raw[k] == '"' || name_raw[k] == '\\') name_esc[ni++] = '\\';
            name_esc[ni++] = name_raw[k];
        }
        name_esc[ni] = '\0';

        const char *lo_j = (!st->is_bot && st->loadout_json && st->loadout_json[0]) ? st->loadout_json : "{}";
        const char *op_j = (!st->is_bot && st->ops_json && st->ops_json[0]) ? st->ops_json : "{}";
        const char *no_j = (!st->is_bot && st->not_owned_json && st->not_owned_json[0]) ? st->not_owned_json : "[]";
        const char *dy_j = (!st->is_bot && st->diy_json && st->diy_json[0]) ? st->diy_json : "{}";
        const char *sk_j = (!st->is_bot && st->skins_json && st->skins_json[0]) ? st->skins_json : "{}";
        const char *bb_s = (st->is_bot && st->band_id[0]) ? st->band_id : "";
        size_t need_seat = 360u + strlen(lo_j) + strlen(op_j) + strlen(no_j) + strlen(dy_j) + strlen(sk_j);
        if (pos + need_seat >= req_cap) break;
        pos += (size_t)snprintf(
            req + pos, req_cap - pos,
            "%s{\"seat\":%d,\"playerId\":\"%s\",\"name\":\"%s\",\"isBot\":%s,\"bandId\":\"%s\","
            "\"loadout\":%s,\"ops\":%s,\"notOwned\":%s,\"diy\":%s,\"skins\":%s}",
            emitted ? "," : "", emitted, pid_esc, name_esc, st->is_bot ? "true" : "false", bb_s,
            lo_j, op_j, no_j, dy_j, sk_j);
        emitted++;
    }
    if (pos + 4u >= req_cap) {
        free(req);
        return false;
    }
    req[pos++] = ']';
    req[pos++] = '}';
    req[pos] = '\0';

    /* Pick least-loaded game-node (with round-robin tie break) and try up to game_node_count */
    uint32_t order[SH_CPROXY_MAX_NODES];
    uint32_t ncnt = srv->game_node_count;
    for (uint32_t i = 0u; i < ncnt; i++) {
        order[i] = (srv->game_node_rr + i) % ncnt;
    }
    /* Sort by (unhealthy last, active_matches ascending) */
    for (uint32_t i = 0u; i < ncnt; i++) {
        for (uint32_t j = i + 1u; j < ncnt; j++) {
            const ShClusterNode *a = &srv->game_nodes[order[i]];
            const ShClusterNode *b = &srv->game_nodes[order[j]];
            bool b_better = (b->healthy && !a->healthy) ||
                            (b->healthy == a->healthy && b->active_matches < a->active_matches);
            if (b_better) {
                uint32_t tmp = order[i];
                order[i] = order[j];
                order[j] = tmp;
            }
        }
    }

    char *resp = (char *)malloc(16384u);
    if (!resp) {
        free(req);
        return false;
    }

    int32_t chosen_idx = -1;
    size_t resp_len = 0u;
    for (uint32_t attempt = 0u; attempt < ncnt; attempt++) {
        uint32_t gni = order[attempt];
        ShClusterNode *gn = &srv->game_nodes[gni];
        ShClusterRpcResponse rresp;
        memset(&rresp, 0, sizeof(rresp));
        ShClusterProxyStatus st = sh_cluster_rpc_call(
            gn->host, gn->port, "/_cluster/rpc/prepare",
            &gn->rpc_auth, req, pos, 3000, resp, 16384u, &rresp);
        bool ok_flag = false;
        if (st == SH_CPROXY_OK && rresp.http_status == 200 &&
            js_get_bool((const uint8_t *)resp, rresp.body_len, "ok", &ok_flag) && ok_flag) {
            gn->healthy = true;
            gn->consecutive_failures = 0u;
            gn->last_health_ms = now_ms;
            chosen_idx = (int32_t)gni;
            resp_len = rresp.body_len;
            srv->game_node_rr = (gni + 1u) % ncnt;
            break;
        }
        fprintf(stderr, "[cluster] prepare %s (%s:%u) failed: st=%d http=%d body=%.*s\n",
                gn->node_id, gn->host, (unsigned)gn->port, (int)st, rresp.http_status,
                (int)(rresp.body_len < 200u ? rresp.body_len : 200u), resp);
        gn->consecutive_failures++;
        if (gn->consecutive_failures >= 2u) gn->healthy = false;
    }

    free(req);
    if (chosen_idx < 0) {
        free(resp);
        return false;
    }

    ShClusterNode *gn = &srv->game_nodes[chosen_idx];
    ShRoomMatch *rm = &srv->room_matches[room_idx];
    memset(rm, 0, sizeof(*rm));
    rm->room_idx = room_idx;
    rm->seat_count = num_players;
    rm->remote_match = true;
    rm->remote_node_idx = chosen_idx;
    rm->remote_match_id = match_id;
    snprintf(rm->remote_room_code, sizeof(rm->remote_room_code), "%s", r->code);
    for (int32_t ms = 0; ms < num_players; ms++) {
        rm->seat_sessions[ms] = seat_sessions[ms];
    }

    /* Extract per-seat tickets ("t0", "t1", ... plus fallback "ticket" for seat 0) */
    for (int32_t ms = 0; ms < num_players; ms++) {
        if (seat_sessions[ms] < 0) continue;
        char kname[16];
        snprintf(kname, sizeof(kname), "t%d", ms);
        if (!js_get_string((const uint8_t *)resp, resp_len, kname,
                           rm->remote_tickets[ms], sizeof(rm->remote_tickets[ms]))) {
            if (ms == 0) {
                (void)js_get_string((const uint8_t *)resp, resp_len, "ticket",
                                    rm->remote_tickets[0], sizeof(rm->remote_tickets[0]));
            }
        }
    }
    free(resp);

    gn->active_matches++;
    srv->remote_matches++;
    srv->active_matches++;
    return true;
}

/* =========================================================================
 * Part 6: WebSocket & Cluster Link RX Frame Engine
 * ========================================================================= */

static void conn_process_ws(ShServer *srv, int32_t idx) {
    ShConn *c = &srv->conns[idx];
    size_t consumed = 0u;
    int64_t now_ms = srv_now_ms();
    size_t max_frame_sz = (c->state == SH_CONN_CLUSTER ||
                           c->state == SH_CONN_COORD_LINK ||
                           c->state == SH_CONN_GAME_LINK)
                              ? SH_LINK_MAX_FRAME
                              : srv->cfg.ws_max_payload;

    while (c->active && consumed < c->rx_len) {
        ShWsFrame frame;
        ShWsStatus st = sh_ws_parse_frame(
            c->rx_buf + consumed, c->rx_len - consumed, max_frame_sz, &frame);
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
        /* RFC 6455: client->server frames MUST be masked; server->client (ws_is_client) MUST NOT be masked */
        if (!c->ws_is_client && !frame.masked) {
            conn_send_ws_close(srv, idx, 1002u, "unmasked frame");
            conn_close(srv, idx);
            return;
        }

        uint8_t *mut_payload = (uint8_t *)(c->rx_buf + consumed + frame.header_len);
        size_t plen = (size_t)frame.payload_len;
        if (frame.masked) {
            sh_ws_mask_inplace(mut_payload, plen, frame.mask_key);
        }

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

        /* ---- A. Ingress outbound link FROM coordinator (SH_CONN_COORD_LINK) ---- */
        if (c->state == SH_CONN_COORD_LINK) {
            if (frame.opcode != SH_WS_OP_BIN || !frame.fin) {
                conn_close(srv, idx);
                return;
            }
            ShLinkDecoded dec;
            ShLinkFanoutTarget targets[256];
            if (sh_link_decode(mut_payload, plen, SH_LINK_FROM_COORDINATOR, &dec, targets, 256u) != SH_LINK_OK) {
                conn_close(srv, idx);
                return;
            }
            if (dec.op == SH_LINK_OP_DATA && dec.data_ptr && dec.data_len > 0u) {
                if (dec.conn_id >= 1u && dec.conn_id <= srv->max_conns) {
                    int32_t cidx = (int32_t)(dec.conn_id - 1u);
                    if (srv->conns[cidx].active && srv->conns[cidx].state == SH_CONN_WS) {
                        ShFrameInspect cinsp;
                        sh_net_inspect_frame(dec.data_ptr, dec.data_len, &cinsp);
                        if (cinsp.valid_object && cinsp.has_type && type_eq(&cinsp, "_cluster.bind")) {
                            srv_ingress_handle_bind(srv, cidx, dec.data_ptr, dec.data_len);
                        } else if (cinsp.valid_object && cinsp.has_type && type_eq(&cinsp, "_cluster.unbind")) {
                            srv_ingress_handle_unbind(srv, cidx);
                        } else if (cinsp.valid_object && cinsp.has_type && type_eq(&cinsp, "pong") &&
                                   srv->conns[cidx].game_conn_idx >= 0) {
                            /* Suppress late coordinator pong while bound to a game-node */
                        } else {
                            (void)sh_server_send_text(
                                srv, dec.conn_id, (const char *)dec.data_ptr, dec.data_len, false);
                        }
                    }
                }
            } else if (dec.op == SH_LINK_OP_CLOSE) {
                if (dec.conn_id >= 1u && dec.conn_id <= srv->max_conns) {
                    int32_t cidx = (int32_t)(dec.conn_id - 1u);
                    if (srv->conns[cidx].active && srv->conns[cidx].state == SH_CONN_WS) {
                        conn_send_ws_close(srv, cidx, dec.close_code ? dec.close_code : 1000u, NULL);
                        conn_close(srv, cidx);
                    }
                }
            } else if (dec.op == SH_LINK_OP_FANOUT && dec.data_ptr && dec.data_len > 0u) {
                for (uint32_t ti = 0u; ti < dec.target_count; ti++) {
                    uint32_t cid = targets[ti].conn_id;
                    if (cid >= 1u && cid <= srv->max_conns && srv->conns[cid - 1u].active) {
                        (void)sh_server_send_text(srv, cid, (const char *)dec.data_ptr, dec.data_len, false);
                    }
                }
            }
            continue;
        }

        /* ---- B. Ingress outbound WS FROM game-node (SH_CONN_GAME_LINK) ---- */
        if (c->state == SH_CONN_GAME_LINK) {
            if (frame.opcode == SH_WS_OP_TEXT && frame.fin && plen > 0u) {
                int32_t cidx = c->link_parent_idx;
                if (cidx >= 0 && (uint32_t)cidx < srv->max_conns && srv->conns[cidx].active) {
                    ShFrameInspect ginsp;
                    sh_net_inspect_frame(mut_payload, plen, &ginsp);
                    if (ginsp.valid_object && ginsp.has_type && type_eq(&ginsp, "_cluster.unbind")) {
                        if (srv->conns[cidx].game_conn_idx == idx) {
                            srv->conns[cidx].game_conn_idx = -1;
                        }
                        conn_close(srv, idx);
                        return;
                    }
                    bool internal_ctrl = ginsp.valid_object && ginsp.has_type &&
                                         (type_eq(&ginsp, "cluster.bound") || type_eq(&ginsp, "cluster.started"));
                    if (!internal_ctrl) {
                        bool is_snap = ginsp.valid_object && ginsp.has_type && type_eq(&ginsp, "b.snap");
                        (void)sh_server_send_text(
                            srv, srv->conns[cidx].conn_id, (const char *)mut_payload, plen, is_snap);
                    }
                }
            }
            continue;
        }

        /* ---- C. Coordinator inbound link FROM ingress (SH_CONN_CLUSTER) ---- */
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
            if (dec.op == SH_LINK_OP_OPEN) {
                (void)srv_alloc_virtual_conn(
                    srv, idx, dec.conn_id,
                    (const char *)dec.open_ip_ptr, dec.open_ip_len,
                    (const char *)dec.open_id_ptr, dec.open_id_len, now_ms);
            } else if (dec.op == SH_LINK_OP_CLOSE) {
                int32_t vidx = srv_find_virtual_conn(srv, idx, dec.conn_id);
                if (vidx >= 0) {
                    srv->conns[vidx].link_parent_idx = -1;
                    conn_close(srv, vidx);
                }
            } else if (dec.op == SH_LINK_OP_DATA && dec.data_ptr && dec.data_len > 0u) {
                int32_t vidx = srv_find_virtual_conn(srv, idx, dec.conn_id);
                if (vidx >= 0) {
                    handle_ws_text(srv, vidx, dec.data_ptr, dec.data_len, now_ms);
                } else {
                    /* Legacy unit-test compatibility (direct ping/forward without OP_OPEN) */
                    ShFrameInspect linsp;
                    sh_net_inspect_frame(dec.data_ptr, dec.data_len, &linsp);
                    if (linsp.valid_object && linsp.has_type && type_eq(&linsp, "ping")) {
                        char pong_json[256];
                        int pn = (linsp.has_rid && linsp.rid_raw_len > 0u && linsp.rid_raw_len < 64u)
                                     ? snprintf(pong_json, sizeof(pong_json),
                                                "{\"t\":\"pong\",\"rid\":%.*s,\"loadState\":\"normal\",\"s\":%lld}",
                                                (int)linsp.rid_raw_len, (const char *)linsp.rid_raw_ptr,
                                                (long long)now_ms)
                                     : snprintf(pong_json, sizeof(pong_json),
                                                "{\"t\":\"pong\",\"loadState\":\"normal\",\"s\":%lld}",
                                                (long long)now_ms);
                        if (pn > 0 && (size_t)pn < sizeof(pong_json)) {
                            uint8_t enc_buf[512];
                            size_t elen = sh_link_encode_data(
                                enc_buf, sizeof(enc_buf), dec.conn_id,
                                (const uint8_t *)pong_json, (size_t)pn);
                            if (elen > 0u) {
                                (void)conn_send_ws_frame(srv, idx, SH_WS_OP_BIN, enc_buf, elen, false);
                            }
                        }
                    } else if (dec.conn_id >= 1u && dec.conn_id <= srv->max_conns) {
                        int32_t tidx = (int32_t)(dec.conn_id - 1u);
                        if (tidx != idx && srv->conns[tidx].active && srv->conns[tidx].state == SH_CONN_WS) {
                            (void)sh_server_send_text(
                                srv, dec.conn_id, (const char *)dec.data_ptr, dec.data_len, false);
                        }
                    }
                }
            }
            if (srv->cfg.on_cluster_frame) {
                srv->cfg.on_cluster_frame(srv, c->conn_id, &dec, targets, srv->cfg.user_data);
            }
            continue;
        }

        /* Standard client WebSocket (/ws): strictly UTF-8 TEXT frames */
        if (frame.opcode == SH_WS_OP_BIN) {
            send_err_json(srv, idx, "BAD_MSG", "binary frames not allowed", NULL);
            continue;
        }

        const uint8_t *msg_ptr = NULL;
        size_t msg_len = 0u;
        bool msg_compressed = false;
        bool frame_rsv1 = (frame.rsv & SH_WS_RSV1_BIT) != 0u;

        if (frame.opcode == SH_WS_OP_TEXT) {
            if (c->frag_active) {
                conn_send_ws_close(srv, idx, 1002u, "unexpected text during fragment");
                conn_close(srv, idx);
                return;
            }
            if (frame_rsv1 && !c->deflate_enabled) {
                conn_send_ws_close(srv, idx, 1002u, "unexpected rsv1");
                conn_close(srv, idx);
                return;
            }
            if (frame.fin) {
                msg_ptr = mut_payload;
                msg_len = plen;
                msg_compressed = frame_rsv1;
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
                c->frag_compressed = frame_rsv1;
                continue;
            }
        } else if (frame.opcode == SH_WS_OP_CONT) {
            if (!c->frag_active) {
                conn_send_ws_close(srv, idx, 1002u, "unexpected continuation");
                conn_close(srv, idx);
                return;
            }
            if (frame_rsv1) {
                conn_send_ws_close(srv, idx, 1002u, "rsv1 on continuation");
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
            msg_compressed = c->frag_compressed;
            c->frag_active = false;
            c->frag_compressed = false;
            c->frag_len = 0u;
        } else {
            conn_send_ws_close(srv, idx, 1002u, "unsupported opcode");
            conn_close(srv, idx);
            return;
        }

        if (msg_compressed) {
            size_t max_out = srv->cfg.ws_max_payload ? srv->cfg.ws_max_payload : SH_DEFLATE_DEFAULT_MAX_OUT;
            ShWsDeflateCtx *dctx = srv_get_deflate_ctx(srv, c->deflate_srv_wb);
            if (!dctx || !srv_ensure_u8_buf(&srv->inflate_buf, &srv->inflate_cap, max_out)) {
                conn_send_ws_close(srv, idx, 1011u, "deflate unavailable");
                conn_close(srv, idx);
                return;
            }
            size_t inflated_len = 0u;
            ShDeflateStatus dst = sh_ws_deflate_decompress(
                dctx, msg_ptr, msg_len, srv->inflate_buf, srv->inflate_cap, max_out, &inflated_len);
            if (dst == SH_DEFLATE_TOO_LARGE) {
                conn_send_ws_close(srv, idx, 1009u, "decompressed payload too large");
                conn_close(srv, idx);
                return;
            }
            if (dst != SH_DEFLATE_OK) {
                conn_send_ws_close(srv, idx, 1007u, "invalid deflate payload");
                conn_close(srv, idx);
                return;
            }
            msg_ptr = srv->inflate_buf;
            msg_len = inflated_len;
        }

        if (!sh_utf8_valid(msg_ptr, msg_len)) {
            send_err_json(srv, idx, "BAD_MSG", "invalid utf-8", NULL);
            conn_send_ws_close(srv, idx, 1007u, "invalid utf-8");
            conn_close(srv, idx);
            return;
        }

        if (c->use_lanes) {
            ShLaneCbCtx lc = { .srv = srv, .conn_idx = idx, .now_ms = now_ms };
            ShLaneStatus lst = sh_lane_rx(
                &c->lanes, 0, msg_ptr, msg_len, (uint64_t)now_ms, lane_deliver_trampoline, &lc);
            if (lst != SH_LANE_OK && c->active) {
                send_err_json(srv, idx, "BAD_MSG", "bad lane frame", NULL);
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
    const char *lane_ptr = NULL;
    size_t lane_len = 0u;
    size_t i = 0u;
    while (i < hlen) {
        while (i < hlen && (hdr[i] == ' ' || hdr[i] == '\t' || hdr[i] == ',')) i++;
        size_t s = i;
        while (i < hlen && hdr[i] != ',') i++;
        size_t e = i;
        while (e > s && (hdr[e - 1u] == ' ' || hdr[e - 1u] == '\t')) e--;
        size_t n = e - s;
        if (n == 0u) continue;
        if (n == 8u && memcmp(hdr + s, "sp.plain", 8u) == 0) {
            found_plain = true;
        } else if (!lane_ptr && n > 10u && n < out_cap && memcmp(hdr + s, "sp.lanes1.", 10u) == 0) {
            lane_ptr = hdr + s;
            lane_len = n;
        }
    }
    /* Prefer sp.plain whenever offered (real browsers offer sp.plain alongside sp.lanes1.*) */
    if (found_plain && out_cap >= 9u) {
        memcpy(out, "sp.plain", 9u);
        *out_use_lanes = false;
        return true;
    }
    if (lane_ptr && lane_len > 0u && lane_len < out_cap) {
        memcpy(out, lane_ptr, lane_len);
        out[lane_len] = '\0';
        *out_use_lanes = true;
        return true;
    }
    return false;
}

static const char *mime_for_path(const char *path) {
    const char *dot = strrchr(path, '.');
    if (!dot) return "application/octet-stream";
    if (strcasecmp(dot, ".html") == 0 || strcasecmp(dot, ".htm") == 0) return "text/html; charset=utf-8";
    if (strcasecmp(dot, ".js") == 0 || strcasecmp(dot, ".mjs") == 0)   return "text/javascript; charset=utf-8";
    if (strcasecmp(dot, ".css") == 0)   return "text/css; charset=utf-8";
    if (strcasecmp(dot, ".wasm") == 0)  return "application/wasm";
    if (strcasecmp(dot, ".json") == 0)  return "application/json; charset=utf-8";
    if (strcasecmp(dot, ".woff2") == 0) return "font/woff2";
    if (strcasecmp(dot, ".woff") == 0)  return "font/woff";
    if (strcasecmp(dot, ".ttf") == 0)   return "font/ttf";
    if (strcasecmp(dot, ".otf") == 0)   return "font/otf";
    if (strcasecmp(dot, ".png") == 0)   return "image/png";
    if (strcasecmp(dot, ".webp") == 0)  return "image/webp";
    if (strcasecmp(dot, ".svg") == 0)   return "image/svg+xml";
    if (strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0) return "image/jpeg";
    if (strcasecmp(dot, ".gif") == 0)   return "image/gif";
    if (strcasecmp(dot, ".ico") == 0)   return "image/x-icon";
    if (strcasecmp(dot, ".mp3") == 0)   return "audio/mpeg";
    if (strcasecmp(dot, ".m4a") == 0)   return "audio/mp4";
    if (strcasecmp(dot, ".aac") == 0)   return "audio/aac";
    if (strcasecmp(dot, ".ogg") == 0 || strcasecmp(dot, ".oga") == 0) return "audio/ogg";
    if (strcasecmp(dot, ".opus") == 0)  return "audio/opus";
    if (strcasecmp(dot, ".wav") == 0)   return "audio/wav";
    if (strcasecmp(dot, ".txt") == 0 || strcasecmp(dot, ".md") == 0 ||
        strcasecmp(dot, ".atlas") == 0) return "text/plain; charset=utf-8";
    if (strcasecmp(dot, ".skel") == 0 || strcasecmp(dot, ".bin") == 0) return "application/octet-stream";
    return "application/octet-stream";
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool has_hex16_bust_prefix(const char *s) {
    if (!s || s[0] != '~') return false;
    for (int i = 1; i <= 16; i++) {
        if (hex_val(s[i]) < 0) return false;
    }
    return s[17] == '/';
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
    return true;
}

static void send_http_response_ex(
    ShServer *srv, int32_t idx, int status, const char *status_text,
    const char *content_type, const char *extra_hdrs,
    const char *body, size_t body_len, bool omit_content_len, bool close_conn)
{
    ShConn *c = &srv->conns[idx];
    char hdr[1024];
    int pos = snprintf(hdr, sizeof(hdr), "HTTP/1.1 %d %s\r\n", status, status_text);
    if (pos <= 0 || (size_t)pos >= sizeof(hdr)) {
        conn_close(srv, idx);
        return;
    }
    if (content_type && content_type[0]) {
        int n = snprintf(hdr + pos, sizeof(hdr) - (size_t)pos, "Content-Type: %s\r\n", content_type);
        if (n <= 0 || (size_t)(pos + n) >= sizeof(hdr)) { conn_close(srv, idx); return; }
        pos += n;
    }
    if (!omit_content_len) {
        int n = snprintf(hdr + pos, sizeof(hdr) - (size_t)pos, "Content-Length: %zu\r\n", body_len);
        if (n <= 0 || (size_t)(pos + n) >= sizeof(hdr)) { conn_close(srv, idx); return; }
        pos += n;
    }
    if (extra_hdrs && extra_hdrs[0]) {
        int n = snprintf(hdr + pos, sizeof(hdr) - (size_t)pos, "%s", extra_hdrs);
        if (n <= 0 || (size_t)(pos + n) >= sizeof(hdr)) { conn_close(srv, idx); return; }
        pos += n;
    }
    int tail = snprintf(
        hdr + pos, sizeof(hdr) - (size_t)pos,
        "X-Content-Type-Options: nosniff\r\n"
        "Referrer-Policy: same-origin\r\n"
        "Connection: %s\r\n"
        "\r\n",
        close_conn ? "close" : "keep-alive");
    if (tail <= 0 || (size_t)(pos + tail) >= sizeof(hdr)) {
        conn_close(srv, idx);
        return;
    }
    pos += tail;

    c->close_after_tx = close_conn;
    if (!tx_ring_append(srv, c, (const uint8_t *)hdr, (size_t)pos)) {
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

static void send_http_response(
    ShServer *srv, int32_t idx, int status, const char *status_text,
    const char *content_type, const char *body, size_t body_len, bool close_conn)
{
    send_http_response_ex(srv, idx, status, status_text, content_type, NULL,
                          body, body_len, false, close_conn);
}

/* Returns: 1 = satisfiable single byte range, 0 = ignore/no range, -1 = 416 unsatisfiable */
static int parse_http_range(
    const char *hdr, size_t hlen, size_t fsize, size_t *out_start, size_t *out_end)
{
    if (!hdr || hlen < 7u || strncasecmp(hdr, "bytes=", 6u) != 0) return 0;
    const char *p = hdr + 6u;
    const char *end = hdr + hlen;
    if (memchr(p, ',', (size_t)(end - p)) != NULL) return 0; /* ignore multi-range */
    const char *dash = (const char *)memchr(p, '-', (size_t)(end - p));
    if (!dash) return 0;
    if (fsize == 0u) return -1;

    if (dash == p) {
        /* Suffix range: bytes=-N */
        const char *q = dash + 1u;
        if (q >= end) return -1;
        size_t suf = 0u;
        while (q < end) {
            if (*q < '0' || *q > '9') return 0;
            if (suf > (SIZE_MAX / 10u)) return -1;
            suf = suf * 10u + (size_t)(*q - '0');
            q++;
        }
        if (suf == 0u) return -1;
        *out_start = (suf >= fsize) ? 0u : (fsize - suf);
        *out_end = fsize - 1u;
        return 1;
    }

    size_t st = 0u;
    for (const char *q = p; q < dash; q++) {
        if (*q < '0' || *q > '9') return 0;
        if (st > (SIZE_MAX / 10u)) return -1;
        st = st * 10u + (size_t)(*q - '0');
    }
    if (st >= fsize) return -1;

    size_t en = fsize - 1u;
    if (dash + 1u < end) {
        en = 0u;
        for (const char *q = dash + 1u; q < end; q++) {
            if (*q < '0' || *q > '9') return 0;
            if (en > (SIZE_MAX / 10u)) return -1;
            en = en * 10u + (size_t)(*q - '0');
        }
        if (en < st) return -1;
        if (en >= fsize) en = fsize - 1u;
    }
    *out_start = st;
    *out_end = en;
    return 1;
}

static bool rel_path_is_safe(const char *rel) {
    if (!rel || rel[0] == '\0') return false;
    const char *p = rel;
    while (*p) {
        if ((unsigned char)*p < 0x20u || *p == '\\') return false;
        p++;
    }
    p = rel;
    while (*p) {
        while (*p == '/') p++;
        const char *seg = p;
        while (*p && *p != '/') p++;
        size_t slen = (size_t)(p - seg);
        if (slen == 2u && seg[0] == '.' && seg[1] == '.') return false;
    }
    return true;
}

static bool serve_file_from_root_hdr(
    ShServer *srv, int32_t idx,
    const char *root, size_t root_len, const char *rel_path,
    bool is_head, const char *range_hdr, size_t range_len,
    bool close_conn, bool *out_not_found, bool immutable, const char *extra_hdr)
{
    if (out_not_found) *out_not_found = false;
    if (!root || root_len == 0u || !rel_path) {
        if (out_not_found) { *out_not_found = true; return false; }
        const char *nf = "Not Found\n";
        send_http_response(srv, idx, 404, "Not Found", "text/plain; charset=utf-8",
                           is_head ? NULL : nf, strlen(nf), close_conn);
        return false;
    }

    while (*rel_path == '/') rel_path++;
    if (!rel_path_is_safe(rel_path)) {
        const char *fb = "Forbidden\n";
        send_http_response(srv, idx, 403, "Forbidden", "text/plain; charset=utf-8",
                           is_head ? NULL : fb, strlen(fb), close_conn);
        return false;
    }

    char candidate[PATH_MAX];
    int cn = snprintf(candidate, sizeof(candidate), "%s/%s", root, rel_path);
    if (cn <= 0 || (size_t)cn >= sizeof(candidate) ||
        strncmp(candidate, root, root_len) != 0 ||
        (candidate[root_len] != '/' && candidate[root_len] != '\0')) {
        const char *fb = "Forbidden\n";
        send_http_response(srv, idx, 403, "Forbidden", "text/plain; charset=utf-8",
                           is_head ? NULL : fb, strlen(fb), close_conn);
        return false;
    }

    int fd = open(candidate, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == EACCES || errno == EPERM) {
            const char *fb = "Forbidden\n";
            send_http_response(srv, idx, 403, "Forbidden", "text/plain; charset=utf-8",
                               is_head ? NULL : fb, strlen(fb), close_conn);
            return false;
        }
        if (out_not_found) { *out_not_found = true; return false; }
        const char *nf = "Not Found\n";
        send_http_response(srv, idx, 404, "Not Found", "text/plain; charset=utf-8",
                           is_head ? NULL : nf, strlen(nf), close_conn);
        return false;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        if (out_not_found) { *out_not_found = true; return false; }
        const char *nf = "Not Found\n";
        send_http_response(srv, idx, 404, "Not Found", "text/plain; charset=utf-8",
                           is_head ? NULL : nf, strlen(nf), close_conn);
        return false;
    }

    ShConn *c = &srv->conns[idx];
    const char *mime = mime_for_path(candidate);
    size_t fsize = (size_t)st.st_size;
    size_t rstart = 0u, rend = (fsize > 0u) ? (fsize - 1u) : 0u;
    int rstatus = 0;
    if (range_hdr && range_len > 0u) {
        rstatus = parse_http_range(range_hdr, range_len, fsize, &rstart, &rend);
    }
    if (rstatus < 0) {
        close(fd);
        char extra[128];
        snprintf(extra, sizeof(extra), "Content-Range: bytes */%zu\r\n", fsize);
        send_http_response_ex(srv, idx, 416, "Range Not Satisfiable", "text/plain",
                              extra, NULL, 0u, false, close_conn);
        return true;
    }

    size_t send_len = (rstatus == 1) ? (rend - rstart + 1u) : fsize;
    const char *cc_hdr = immutable ? "Cache-Control: public, max-age=31536000, immutable\r\n" : "";
    const char *xhdr = (extra_hdr && extra_hdr[0]) ? extra_hdr : "";
    char hdr[1024];
    int hlen = 0;
    if (rstatus == 1) {
        hlen = snprintf(
            hdr, sizeof(hdr),
            "HTTP/1.1 206 Partial Content\r\n"
            "Content-Type: %s\r\n"
            "Content-Length: %zu\r\n"
            "Accept-Ranges: bytes\r\n"
            "Content-Range: bytes %zu-%zu/%zu\r\n"
            "%s%s"
            "X-Content-Type-Options: nosniff\r\n"
            "Referrer-Policy: same-origin\r\n"
            "Connection: %s\r\n"
            "\r\n",
            mime, send_len, rstart, rend, fsize, cc_hdr, xhdr, close_conn ? "close" : "keep-alive");
    } else {
        hlen = snprintf(
            hdr, sizeof(hdr),
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: %s\r\n"
            "Content-Length: %zu\r\n"
            "Accept-Ranges: bytes\r\n"
            "%s%s"
            "X-Content-Type-Options: nosniff\r\n"
            "Referrer-Policy: same-origin\r\n"
            "Connection: %s\r\n"
            "\r\n",
            mime, send_len, cc_hdr, xhdr, close_conn ? "close" : "keep-alive");
    }
    if (hlen <= 0 || (size_t)hlen >= sizeof(hdr)) {
        close(fd);
        conn_close(srv, idx);
        return false;
    }

    c->close_after_tx = close_conn;
    if (!is_head && send_len > 0u) {
        fd_set_cork(c, true);
        c->static_fd = fd;
        c->static_offset = (off_t)rstart;
        c->static_remaining = send_len;
    } else {
        close(fd);
        srv->stats.static_files_served++;
    }

    if (!tx_ring_append(srv, c, (const uint8_t *)hdr, (size_t)hlen)) {
        conn_close(srv, idx);
        return false;
    }
    (void)conn_flush_tx(srv, idx);
    return true;
}

static bool serve_file_from_root_ex(
    ShServer *srv, int32_t idx,
    const char *root, size_t root_len, const char *rel_path,
    bool is_head, const char *range_hdr, size_t range_len,
    bool close_conn, bool *out_not_found, bool immutable)
{
    return serve_file_from_root_hdr(srv, idx, root, root_len, rel_path, is_head,
                                    range_hdr, range_len, close_conn, out_not_found, immutable, NULL);
}

static bool serve_file_from_root(
    ShServer *srv, int32_t idx,
    const char *root, size_t root_len, const char *rel_path,
    bool is_head, const char *range_hdr, size_t range_len,
    bool close_conn, bool *out_not_found)
{
    return serve_file_from_root_ex(srv, idx, root, root_len, rel_path, is_head,
                                   range_hdr, range_len, close_conn, out_not_found, false);
}

static bool http_check_same_origin(
    const char *host, size_t host_len,
    const char *origin, size_t origin_len,
    const char *sec_fetch_site, size_t sfs_len)
{
    if (sec_fetch_site && sfs_len > 0u) {
        bool ok_sfs =
            (sfs_len == 11u && strncasecmp(sec_fetch_site, "same-origin", 11u) == 0) ||
            (sfs_len == 4u  && strncasecmp(sec_fetch_site, "none", 4u) == 0);
        if (!ok_sfs) return false;
    }
    if (origin && origin_len > 0u) {
        const char *scheme_end = NULL;
        if (origin_len > 7u && strncasecmp(origin, "http://", 7u) == 0) {
            scheme_end = origin + 7u;
        } else if (origin_len > 8u && strncasecmp(origin, "https://", 8u) == 0) {
            scheme_end = origin + 8u;
        } else {
            return false;
        }
        const char *oend = origin + origin_len;
        const char *slash = (const char *)memchr(scheme_end, '/', (size_t)(oend - scheme_end));
        if (slash) oend = slash;
        size_t ohost_len = (size_t)(oend - scheme_end);
        if (!host || host_len == 0u || ohost_len != host_len) return false;
        if (strncasecmp(scheme_end, host, host_len) != 0) return false;
    }
    return true;
}

static bool rx_buf_ensure(ShServer *srv, ShConn *c, size_t min_free);

static bool parse_u64_ascii(const char *s, size_t len, uint64_t *out) {
    if (!s || len == 0u || len > 18u) return false;
    uint64_t v = 0u;
    for (size_t i = 0u; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10u + (uint64_t)(s[i] - '0');
    }
    *out = v;
    return true;
}

static void copy_hdr_val(const char *val, size_t vlen, char *dst, size_t dst_cap) {
    if (!dst || dst_cap == 0u) return;
    if (!val || vlen == 0u || vlen >= dst_cap) {
        dst[0] = '\0';
        return;
    }
    memcpy(dst, val, vlen);
    dst[vlen] = '\0';
}

static bool parse_cookie_value(
    const char *cookie_hdr, size_t cookie_len, const char *name,
    char *out, size_t out_cap)
{
    if (!cookie_hdr || cookie_len == 0u || !name || !out || out_cap == 0u) return false;
    size_t nlen = strlen(name);
    size_t i = 0u;
    while (i < cookie_len) {
        while (i < cookie_len && (cookie_hdr[i] == ' ' || cookie_hdr[i] == '\t' || cookie_hdr[i] == ';')) i++;
        size_t s = i;
        while (i < cookie_len && cookie_hdr[i] != ';') i++;
        size_t e = i;
        while (e > s && (cookie_hdr[e - 1u] == ' ' || cookie_hdr[e - 1u] == '\t')) e--;
        if (e - s > nlen + 1u &&
            memcmp(cookie_hdr + s, name, nlen) == 0 &&
            cookie_hdr[s + nlen] == '=') {
            const char *v = cookie_hdr + s + nlen + 1u;
            size_t vl = (size_t)((cookie_hdr + e) - v);
            if (vl > 0u && vl < out_cap) {
                memcpy(out, v, vl);
                out[vl] = '\0';
                return true;
            }
        }
    }
    return false;
}

static void srv_handle_cluster_rpc(
    ShServer *srv, int32_t idx, const uint8_t *body, size_t body_len,
    int64_t now_ms, bool conn_close_hdr)
{
    char method[64] = "";
    if (!js_get_string(body, body_len, "method", method, sizeof(method)) &&
        !js_get_string(body, body_len, "op", method, sizeof(method))) {
        const char *bad = "{\"ok\":false,\"err\":\"missing_method\"}";
        send_http_response(srv, idx, 400, "Bad Request", "application/json",
                           bad, strlen(bad), conn_close_hdr);
        return;
    }

    if (strcmp(method, "health") == 0) {
        ShServerStats st;
        sh_server_get_stats(srv, &st);
        bool maint = srv->has_online_limit && srv->online_limit.values.maintenance;
        char resp[512];
        int n = snprintf(
            resp, sizeof(resp),
            "{\"ok\":true,\"role\":\"%s\",\"nodeId\":\"%s\",\"online\":%u,"
            "\"rooms\":%u,\"activeMatches\":%u,\"maintenance\":%s}",
            srv_role_str(srv->cfg.role), srv->node_id,
            st.online, st.rooms, st.active_matches, maint ? "true" : "false");
        send_http_response_ex(srv, idx, 200, "OK", "application/json",
                              "Cache-Control: no-store\r\n",
                              resp, (size_t)n, false, conn_close_hdr);
        return;
    }

    if (strcmp(method, "match.status") == 0) {
        ShServerStats st;
        sh_server_get_stats(srv, &st);
        char resp[256];
        int n = snprintf(
            resp, sizeof(resp),
            "{\"ok\":true,\"activeMatches\":%u,\"rooms\":%u,\"preparedMatches\":%llu}",
            st.active_matches, st.rooms, (unsigned long long)srv->prepared_matches);
        send_http_response_ex(srv, idx, 200, "OK", "application/json",
                              "Cache-Control: no-store\r\n",
                              resp, (size_t)n, false, conn_close_hdr);
        return;
    }

    if (strcmp(method, "node.telemetry") == 0) {
        char nid[SH_CPROXY_NODE_ID_MAX] = "";
        (void)js_get_string(body, body_len, "nodeId", nid, sizeof(nid));
        bool matched = false;
        if (nid[0] != '\0') {
            for (uint32_t gi = 0u; gi < srv->game_node_count; gi++) {
                ShClusterNode *gn = &srv->game_nodes[gi];
                if (strcmp(gn->node_id, nid) != 0) continue;
                char ls[16] = "normal";
                int64_t win_ms = SH_SRV_PERF_SAMPLE_MS, age_ms = 0, am = -1;
                double cpu = 0.0, rss = 0.0, heap = 0.0, elu = 0.0, p95 = 0.0, p99 = 0.0;
                (void)js_get_string(body, body_len, "loadState", ls, sizeof(ls));
                (void)js_get_i64(body, body_len, "windowMs", &win_ms);
                (void)js_get_i64(body, body_len, "ageMs", &age_ms);
                (void)js_get_i64(body, body_len, "activeMatches", &am);
                (void)js_get_f64(body, body_len, "cpuPercent", &cpu);
                (void)js_get_f64(body, body_len, "rssMiB", &rss);
                (void)js_get_f64(body, body_len, "heapMiB", &heap);
                (void)js_get_f64(body, body_len, "eluPercent", &elu);
                (void)js_get_f64(body, body_len, "p95Ms", &p95);
                (void)js_get_f64(body, body_len, "p99Ms", &p99);
                if (win_ms < 1) win_ms = 1;
                if (win_ms > 300000) win_ms = 300000;
                if (age_ms < 0) age_ms = 0;
                if (age_ms > SH_SRV_TELEMETRY_STALE_MS) age_ms = SH_SRV_TELEMETRY_STALE_MS;
                gn->healthy = true;
                gn->consecutive_failures = 0u;
                gn->last_health_ms = now_ms;
                if (am >= 0 && am <= 100000) gn->active_matches = (uint32_t)am;
                gn->has_telemetry = true;
                gn->telemetry_at_ms = now_ms;
                gn->window_ms = (int32_t)win_ms;
                gn->sample_age_ms = (int32_t)age_ms;
                gn->cpu_percent = perf_round1(cpu);
                gn->rss_mib = perf_round1(rss);
                gn->heap_mib = perf_round1(heap);
                gn->elu_percent = perf_round1(elu);
                gn->p95_ms = perf_round1(p95);
                gn->p99_ms = perf_round1(p99);
                snprintf(gn->load_state, sizeof(gn->load_state), "%s",
                         srv_is_valid_load_state(ls) ? ls : srv_perf_classify_load(elu, p95));
                matched = true;
                break;
            }
        }
        char resp[96];
        int n = snprintf(resp, sizeof(resp), "{\"ok\":true,\"matched\":%s}", matched ? "true" : "false");
        send_http_response_ex(srv, idx, 200, "OK", "application/json",
                              "Cache-Control: no-store\r\n",
                              resp, (size_t)n, false, conn_close_hdr);
        return;
    }

    if (strcmp(method, "match.kicked") == 0) {
        char rcode[16] = "";
        char kpid[SH_PLAYER_ID_MAX] = "";
        int64_t mid_v = 0;
        (void)js_get_string(body, body_len, "roomCode", rcode, sizeof(rcode));
        (void)js_get_string(body, body_len, "playerId", kpid, sizeof(kpid));
        (void)js_get_i64(body, body_len, "matchId", &mid_v);
        if (kpid[0]) {
            for (uint32_t ridx = 0u; ridx < srv->room_match_cap; ridx++) {
                ShRoomMatch *rm = &srv->room_matches[ridx];
                if (!rm->remote_match) continue;
                if ((mid_v > 0 && rm->remote_match_id == (uint32_t)mid_v) ||
                    (rcode[0] && strcmp(rm->remote_room_code, rcode) == 0)) {
                    for (int32_t ms = 0; ms < rm->seat_count && ms < SH_MAX_PLAYER_CAPACITY; ms++) {
                        int32_t ss = rm->seat_sessions[ms];
                        if (ss < 0) continue;
                        const ShSession *ks = sh_lobby_get_session(srv->lobby, ss);
                        if (ks && strcmp(ks->player_id, kpid) == 0) {
                            if ((uint32_t)ss < srv->session_map_cap) {
                                int32_t cidx = srv->session_to_conn[ss];
                                if (cidx >= 0 && srv->conns[cidx].active) {
                                    srv_coord_send_unbind_to_conn(srv, cidx, rm->remote_match_id);
                                }
                            }
                            bool rdisp = false;
                            (void)sh_lobby_leave_room(srv->lobby, ss, now_ms, &rdisp);
                            if (!ks->connected) sh_lobby_unregister_session(srv->lobby, ss, now_ms);
                            rm->seat_sessions[ms] = -1;
                            if (!rdisp) broadcast_room_state(srv, (int32_t)ridx, now_ms);
                            break;
                        }
                    }
                    break;
                }
            }
        }
        const char *ok_b = "{\"ok\":true}";
        send_http_response(srv, idx, 200, "OK", "application/json", ok_b, strlen(ok_b), conn_close_hdr);
        return;
    }

    if (strcmp(method, "match.ended") == 0) {
        char rcode[16] = "";
        int64_t mid_v = 0;
        (void)js_get_string(body, body_len, "roomCode", rcode, sizeof(rcode));
        (void)js_get_i64(body, body_len, "matchId", &mid_v);
        bool found = false;
        for (uint32_t ridx = 0u; ridx < srv->room_match_cap; ridx++) {
            ShRoomMatch *rm = &srv->room_matches[ridx];
            if (!rm->remote_match) continue;
            if ((mid_v > 0 && rm->remote_match_id == (uint32_t)mid_v) ||
                (rcode[0] && strcmp(rm->remote_room_code, rcode) == 0)) {
                uint32_t ended_mid = rm->remote_match_id;
                if (rm->remote_node_idx >= 0 && (uint32_t)rm->remote_node_idx < srv->game_node_count) {
                    if (srv->game_nodes[rm->remote_node_idx].active_matches > 0u) {
                        srv->game_nodes[rm->remote_node_idx].active_matches--;
                    }
                }
                if (srv->remote_matches > 0u) srv->remote_matches--;
                if (srv->active_matches > 0u) srv->active_matches--;
                for (int32_t ms = 0; ms < rm->seat_count && ms < SH_MAX_PLAYER_CAPACITY; ms++) {
                    int32_t ss = rm->seat_sessions[ms];
                    if (ss >= 0 && (uint32_t)ss < srv->session_map_cap) {
                        int32_t cidx = srv->session_to_conn[ss];
                        if (cidx >= 0 && srv->conns[cidx].active) {
                            srv_coord_send_unbind_to_conn(srv, cidx, ended_mid);
                        }
                    }
                }
                {
                    const ShRoom *er = sh_lobby_get_room(srv->lobby, (int32_t)ridx);
                    if (er) {
                        uint32_t spc = 0u;
                        const ShSpectator *sps = sh_lobby_room_spectators(er, &spc);
                        for (uint32_t si = 0u; si < spc; si++) {
                            int32_t ss = sps[si].session_idx;
                            if (ss >= 0 && (uint32_t)ss < srv->session_map_cap) {
                                int32_t cidx = srv->session_to_conn[ss];
                                if (cidx >= 0 && srv->conns[cidx].active) {
                                    srv_coord_send_unbind_to_conn(srv, cidx, ended_mid);
                                }
                            }
                        }
                    }
                }
                memset(rm, 0, sizeof(*rm));
                (void)sh_lobby_end_match(srv->lobby, (int32_t)ridx, now_ms);
                broadcast_room_state(srv, (int32_t)ridx, now_ms);
                found = true;
                break;
            }
        }
        char resp[128];
        int n = snprintf(resp, sizeof(resp), "{\"ok\":true,\"found\":%s}", found ? "true" : "false");
        send_http_response_ex(srv, idx, 200, "OK", "application/json",
                              "Cache-Control: no-store\r\n",
                              resp, (size_t)n, false, conn_close_hdr);
        return;
    }

    if (strcmp(method, "ticket.issue") == 0) {
        ShTicketClaims claims;
        memset(&claims, 0, sizeof(claims));
        if (!js_get_string(body, body_len, "sessionId", claims.session_id, sizeof(claims.session_id)) ||
            claims.session_id[0] == '\0') {
            snprintf(claims.session_id, sizeof(claims.session_id), "sess-%llu",
                     (unsigned long long)(++srv->auto_pid_seq));
        }
        if (!js_get_string(body, body_len, "roomCode", claims.room_code, sizeof(claims.room_code)) ||
            claims.room_code[0] == '\0') {
            snprintf(claims.room_code, sizeof(claims.room_code), "AAAA");
        }
        if (!js_get_string(body, body_len, "assignmentId", claims.assignment_id, sizeof(claims.assignment_id)) ||
            claims.assignment_id[0] == '\0') {
            snprintf(claims.assignment_id, sizeof(claims.assignment_id), "asgn-%llu",
                     (unsigned long long)(++srv->auto_pid_seq));
        }
        if (!js_get_string(body, body_len, "nodeId", claims.node_id, sizeof(claims.node_id)) ||
            claims.node_id[0] == '\0') {
            snprintf(claims.node_id, sizeof(claims.node_id), "%s", srv->node_id);
        }
        if (!js_get_string(body, body_len, "role", claims.role, sizeof(claims.role)) ||
            claims.role[0] == '\0') {
            snprintf(claims.role, sizeof(claims.role), "player");
        }
        if (!js_get_string(body, body_len, "build", claims.build, sizeof(claims.build)) ||
            claims.build[0] == '\0') {
            snprintf(claims.build, sizeof(claims.build), "stronghold-c1");
        }
        int64_t proto = 1;
        if (js_get_i64(body, body_len, "protocol", &proto) && proto > 0) {
            claims.protocol = proto;
        } else {
            claims.protocol = 1;
        }

        char ticket[SH_TICKET_MAX_BYTES + 1u];
        size_t tlen = sh_ticket_sign(&srv->ticket_auth, &claims, now_ms, NULL, ticket, sizeof(ticket));
        if (tlen == 0u) {
            const char *bad = "{\"ok\":false,\"err\":\"invalid_ticket_claims\"}";
            send_http_response(srv, idx, 400, "Bad Request", "application/json",
                               bad, strlen(bad), conn_close_hdr);
            return;
        }
        char resp[SH_TICKET_MAX_BYTES + 128u];
        int n = snprintf(resp, sizeof(resp), "{\"ok\":true,\"ticket\":\"%s\"}", ticket);
        send_http_response_ex(srv, idx, 200, "OK", "application/json",
                              "Cache-Control: no-store\r\n",
                              resp, (size_t)n, false, conn_close_hdr);
        return;
    }

    const char *unk = "{\"ok\":false,\"err\":\"unknown_method\"}";
    send_http_response(srv, idx, 400, "Bad Request", "application/json",
                       unk, strlen(unk), conn_close_hdr);
}

static void srv_handle_cluster_prepare(
    ShServer *srv, int32_t idx, const uint8_t *body, size_t body_len,
    int64_t now_ms, bool conn_close_hdr)
{
    uint32_t match_id = 0u;
    int64_t mid_v = 0;
    if (js_get_i64(body, body_len, "matchId", &mid_v) && mid_v > 0 && mid_v <= UINT32_MAX) {
        match_id = (uint32_t)mid_v;
        if (match_id > srv->next_match_id) srv->next_match_id = match_id;
    } else {
        match_id = ++srv->next_match_id;
    }

    char sess_id[SH_PLAYER_ID_MAX];
    if (!js_get_string(body, body_len, "sessionId", sess_id, sizeof(sess_id)) || sess_id[0] == '\0') {
        snprintf(sess_id, sizeof(sess_id), "p%u", match_id);
    }
    char pname[SH_PLAYER_NAME_MAX];
    if (!js_get_string(body, body_len, "playerName", pname, sizeof(pname)) || pname[0] == '\0') {
        snprintf(pname, sizeof(pname), "%s", sess_id);
    }

    /* Optional multi-seat descriptor array from coordinator: seats: [{seat,playerId,name,isBot,loadout,ops,notOwned,diy,skins},...] */
    typedef struct PrepSeat {
        char pid[SH_PLAYER_ID_MAX];
        char name[SH_PLAYER_NAME_MAX];
        char band_id[SH_BAND_ID_MAX];
        bool is_bot;
        const uint8_t *lo_ptr; size_t lo_len;
        const uint8_t *op_ptr; size_t op_len;
        const uint8_t *no_ptr; size_t no_len;
        const uint8_t *dy_ptr; size_t dy_len;
        const uint8_t *sk_ptr; size_t sk_len;
    } PrepSeat;
    PrepSeat pseats[SH_MAX_PLAYER_CAPACITY];
    int32_t pseat_count = 0;
    const uint8_t *sarr = NULL;
    size_t sarr_len = 0u;
    if (js_find_field(body, body_len, "seats", &sarr, &sarr_len) &&
        sarr && sarr_len >= 2u && sarr[0] == '[') {
        size_t p = 1u;
        while (p < sarr_len && pseat_count < SH_MAX_PLAYER_CAPACITY) {
            while (p < sarr_len && sarr[p] != '{') p++;
            if (p >= sarr_len) break;
            size_t ob = p;
            int depth = 0;
            bool in_str = false;
            while (p < sarr_len) {
                uint8_t ch = sarr[p++];
                if (in_str) {
                    if (ch == '\\' && p < sarr_len) { p++; continue; }
                    if (ch == '"') in_str = false;
                } else {
                    if (ch == '"') in_str = true;
                    else if (ch == '{') depth++;
                    else if (ch == '}') { depth--; if (depth == 0) break; }
                }
            }
            size_t olen = p - ob;
            PrepSeat *ps = &pseats[pseat_count];
            memset(ps, 0, sizeof(*ps));
            (void)js_get_string(sarr + ob, olen, "playerId", ps->pid, sizeof(ps->pid));
            (void)js_get_string(sarr + ob, olen, "name", ps->name, sizeof(ps->name));
            (void)js_get_string(sarr + ob, olen, "bandId", ps->band_id, sizeof(ps->band_id));
            (void)js_get_bool(sarr + ob, olen, "isBot", &ps->is_bot);
            (void)js_find_field(sarr + ob, olen, "loadout", &ps->lo_ptr, &ps->lo_len);
            (void)js_find_field(sarr + ob, olen, "ops", &ps->op_ptr, &ps->op_len);
            (void)js_find_field(sarr + ob, olen, "notOwned", &ps->no_ptr, &ps->no_len);
            (void)js_find_field(sarr + ob, olen, "diy", &ps->dy_ptr, &ps->dy_len);
            (void)js_find_field(sarr + ob, olen, "skins", &ps->sk_ptr, &ps->sk_len);
            if (!ps->pid[0]) snprintf(ps->pid, sizeof(ps->pid), "p%u_%d", match_id, pseat_count);
            if (!ps->name[0]) snprintf(ps->name, sizeof(ps->name), "%s", ps->pid);
            pseat_count++;
        }
    }

    int32_t first_human_pi = -1;
    for (int32_t i = 0; i < pseat_count; i++) {
        if (!pseats[i].is_bot) { first_human_pi = i; break; }
    }
    if (first_human_pi >= 0) {
        snprintf(sess_id, sizeof(sess_id), "%s", pseats[first_human_pi].pid);
        snprintf(pname, sizeof(pname), "%s", pseats[first_human_pi].name);
    }

    ShLobbyErr lerr = SH_LOBBY_OK;
    int32_t sidx = sh_lobby_register_session(srv->lobby, sess_id, pname, 0u, false, now_ms, &lerr);
    if (sidx < 0 || !session_map_ensure(srv, sidx)) {
        const char *err_b = "{\"ok\":false,\"err\":\"session_alloc_failed\"}";
        send_http_response(srv, idx, 500, "Internal Server Error", "application/json",
                           err_b, strlen(err_b), conn_close_hdr);
        return;
    }

    ShLobbyRoomCreateOpts ropts;
    memset(&ropts, 0, sizeof(ropts));
    ropts.mode = SH_ROOM_SOLO;
    ropts.difficulty = SH_DIFF_NORMAL;
    ropts.source = SH_SRC_PRIVATE;
    ropts.capacity = 1u;
    ropts.enemy_hp_mul_x100 = 100u;
    ropts.enemy_atk_mul_x100 = 100u;

    char mode_s[16] = "";
    if (js_get_string(body, body_len, "mode", mode_s, sizeof(mode_s))) {
        if (strcasecmp(mode_s, "coop") == 0) {
            ropts.mode = SH_ROOM_COOP;
            ropts.capacity = SH_LOBBY_DEFAULT_CAPACITY;
        }
    }
    if (pseat_count > 1) {
        ropts.mode = SH_ROOM_COOP;
        if (ropts.capacity < (uint8_t)pseat_count) ropts.capacity = (uint8_t)pseat_count;
    }
    char diff_s[16] = "";
    if (js_get_string(body, body_len, "difficulty", diff_s, sizeof(diff_s))) {
        uint8_t d = SH_DIFF_NORMAL;
        if (parse_difficulty_str(diff_s, &d)) ropts.difficulty = d;
    }
    char fixed_code[8] = "";
    if (js_get_string(body, body_len, "roomCode", fixed_code, sizeof(fixed_code)) &&
        strlen(fixed_code) == 4u) {
        for (int k = 0; k < 4; k++) fixed_code[k] = (char)toupper((unsigned char)fixed_code[k]);
        if (sh_room_code_valid(fixed_code)) ropts.fixed_code = fixed_code;
    }
    int64_t bots = 0;
    if (pseat_count == 0 && js_get_i64(body, body_len, "bots", &bots) && bots > 0 && bots < SH_LOBBY_MAX_SEATS) {
        ropts.mode = SH_ROOM_COOP;
        if (ropts.capacity < (uint8_t)(1 + bots)) ropts.capacity = (uint8_t)(1 + bots);
    }

    int32_t room_idx = sh_lobby_create_room(srv->lobby, sidx, &ropts, now_ms, &lerr);
    if (room_idx < 0 || !room_match_ensure(srv, room_idx)) {
        sh_lobby_unregister_session(srv->lobby, sidx, now_ms);
        const char *err_b = "{\"ok\":false,\"err\":\"room_alloc_failed\"}";
        send_http_response(srv, idx, 500, "Internal Server Error", "application/json",
                           err_b, strlen(err_b), conn_close_hdr);
        return;
    }
    const ShRoom *r0_init = sh_lobby_get_room(srv->lobby, room_idx);
    char join_code[8] = "";
    if (r0_init) snprintf(join_code, sizeof(join_code), "%s", r0_init->code);

    if (pseat_count > 0) {
        for (int32_t i = 0; i < pseat_count; i++) {
            if (i == first_human_pi) continue;
            if (pseats[i].is_bot) {
                int8_t bseat = -1;
                (void)sh_lobby_add_bot(srv->lobby, sidx, pseats[i].name, NULL, &bseat);
            } else {
                ShLobbyErr jerr = SH_LOBBY_OK;
                int32_t hs = sh_lobby_register_session(srv->lobby, pseats[i].pid, pseats[i].name, 0u, false, now_ms, &jerr);
                if (hs >= 0 && session_map_ensure(srv, hs) && r0_init) {
                    (void)sh_lobby_join_room(srv->lobby, hs, r0_init->code_key, now_ms);
                    (void)sh_lobby_set_ready(srv->lobby, hs, true);
                }
            }
        }
    } else {
        for (int64_t b = 0; b < bots; b++) {
            char bname[32];
            snprintf(bname, sizeof(bname), "Bot%lld", (long long)(b + 1));
            int8_t bseat = -1;
            (void)sh_lobby_add_bot(srv->lobby, sidx, bname, NULL, &bseat);
        }
    }

    ShRoom *r_mut = (ShRoom *)sh_lobby_get_room(srv->lobby, room_idx);
    if (r_mut) {
        char pv_pre[64] = "";
        if (js_get_string(body, body_len, "version", pv_pre, sizeof(pv_pre)) && pv_pre[0]) {
            snprintf(r_mut->version_str, sizeof(r_mut->version_str), "%s", pv_pre);
        }
        char pm_pre[64] = "";
        if (js_get_string(body, body_len, "modeId", pm_pre, sizeof(pm_pre)) && pm_pre[0]) {
            snprintf(r_mut->mode_id, sizeof(r_mut->mode_id), "%s", pm_pre);
        }
        bool ptest = false;
        if (js_get_bool(body, body_len, "test", &ptest)) r_mut->test = ptest;
        int64_t pexp = 0;
        if (js_get_i64(body, body_len, "expFlags", &pexp) && pexp >= 0) r_mut->exp_flags = (uint32_t)pexp;
        int64_t pcap = 0;
        if (js_get_i64(body, body_len, "capacity", &pcap) && pcap >= 1 && pcap <= SH_LOBBY_MAX_SEATS) {
            r_mut->capacity = (uint8_t)pcap;
        }
        int64_t php = 0, patk = 0;
        if (js_get_i64(body, body_len, "enemyHpMulX100", &php) && php >= 100 && php <= 1000) {
            r_mut->enemy_hp_mul_x100 = (uint16_t)php;
        }
        if (js_get_i64(body, body_len, "enemyAtkMulX100", &patk) && patk >= 100 && patk <= 1000) {
            r_mut->enemy_atk_mul_x100 = (uint16_t)patk;
        }
        const uint8_t *pexp_v = NULL;
        size_t pexp_vl = 0u;
        if (js_find_field(body, body_len, "experimental", &pexp_v, &pexp_vl) &&
            pexp_vl >= 2u && pexp_v[0] == '{') {
            (void)parse_experimental_obj(pexp_v, pexp_vl, &r_mut->exp_flags, &r_mut->capacity,
                                         &r_mut->enemy_hp_mul_x100, &r_mut->enemy_atk_mul_x100,
                                         r_mut->enemy_hp_plan, &r_mut->enemy_hp_plan_len);
        }
        for (uint8_t si = 0u; si < r_mut->capacity && si < SH_LOBBY_MAX_SEATS; si++) {
            if (r_mut->seats[si].occupied && !r_mut->seats[si].is_bot) {
                r_mut->seats[si].ready = 1u;
                r_mut->seats[si].content_state = 0u; /* 0 = ready */
            }
        }
    }
    const ShRoom *r = sh_lobby_get_room(srv->lobby, room_idx);
    if (!r || sh_lobby_start_match(srv->lobby, room_idx, now_ms) != SH_LOBBY_OK) {
        sh_lobby_unregister_session(srv->lobby, sidx, now_ms);
        const char *err_b = "{\"ok\":false,\"err\":\"match_start_failed\"}";
        send_http_response(srv, idx, 500, "Internal Server Error", "application/json",
                           err_b, strlen(err_b), conn_close_hdr);
        return;
    }

    uint32_t player_ids[SH_MAX_PLAYER_CAPACITY];
    uint8_t is_bot_flags[SH_MAX_PLAYER_CAPACITY];
    int32_t seat_sessions[SH_MAX_PLAYER_CAPACITY];
    char *seat_lo_alloc[SH_MAX_PLAYER_CAPACITY];
    char *seat_op_alloc[SH_MAX_PLAYER_CAPACITY];
    char *seat_no_alloc[SH_MAX_PLAYER_CAPACITY];
    char *seat_dy_alloc[SH_MAX_PLAYER_CAPACITY];
    char *seat_sk_alloc[SH_MAX_PLAYER_CAPACITY];
    const char *seat_lo[SH_MAX_PLAYER_CAPACITY];
    const char *seat_op[SH_MAX_PLAYER_CAPACITY];
    const char *seat_no[SH_MAX_PLAYER_CAPACITY];
    const char *seat_dy[SH_MAX_PLAYER_CAPACITY];
    const char *seat_sk[SH_MAX_PLAYER_CAPACITY];
    const char *seat_bb[SH_MAX_PLAYER_CAPACITY];
    const char *seat_pid_ov[SH_MAX_PLAYER_CAPACITY];
    const char *seat_name_ov[SH_MAX_PLAYER_CAPACITY];
    memset(seat_lo_alloc, 0, sizeof(seat_lo_alloc));
    memset(seat_op_alloc, 0, sizeof(seat_op_alloc));
    memset(seat_no_alloc, 0, sizeof(seat_no_alloc));
    memset(seat_dy_alloc, 0, sizeof(seat_dy_alloc));
    memset(seat_sk_alloc, 0, sizeof(seat_sk_alloc));
    memset(seat_lo, 0, sizeof(seat_lo));
    memset(seat_op, 0, sizeof(seat_op));
    memset(seat_no, 0, sizeof(seat_no));
    memset(seat_dy, 0, sizeof(seat_dy));
    memset(seat_sk, 0, sizeof(seat_sk));
    memset(seat_bb, 0, sizeof(seat_bb));
    memset(seat_pid_ov, 0, sizeof(seat_pid_ov));
    memset(seat_name_ov, 0, sizeof(seat_name_ov));
    int32_t num_players = 0;
    for (uint8_t i = 0; i < r->capacity && num_players < SH_MAX_PLAYER_CAPACITY; i++) {
        const ShSeat *st = &r->seats[i];
        if (!st->occupied || st->left) continue;
        if (st->is_bot) {
            is_bot_flags[num_players] = 1u;
            seat_sessions[num_players] = -1;
            player_ids[num_players] = 100000u + (uint32_t)num_players + 1u;
            seat_pid_ov[num_players] = st->player_id[0] ? st->player_id : NULL;
            seat_name_ov[num_players] = st->name[0] ? st->name : NULL;
            for (int32_t pi = 0; pi < pseat_count; pi++) {
                if (pseats[pi].is_bot &&
                    (strcmp(pseats[pi].name, st->name) == 0 || strcmp(pseats[pi].pid, st->player_id) == 0)) {
                    if (pseats[pi].band_id[0]) seat_bb[num_players] = pseats[pi].band_id;
                    if (pseats[pi].pid[0]) seat_pid_ov[num_players] = pseats[pi].pid;
                    if (pseats[pi].name[0]) seat_name_ov[num_players] = pseats[pi].name;
                    break;
                }
            }
        } else {
            is_bot_flags[num_players] = 0u;
            seat_sessions[num_players] = st->session_idx;
            const ShSession *ms = sh_lobby_get_session(srv->lobby, st->session_idx);
            player_ids[num_players] = (ms && ms->session_id > 0u)
                                          ? ms->session_id
                                          : (uint32_t)(num_players + 1);
            /* Match per-seat loadout/ops/notOwned/diy/skins from prepare payload by playerId */
            const char *want_pid = (ms && ms->player_id[0]) ? ms->player_id : st->player_id;
            for (int32_t pi = 0; pi < pseat_count; pi++) {
                if (!pseats[pi].is_bot && strcmp(pseats[pi].pid, want_pid) == 0) {
                    if (pseats[pi].lo_ptr && pseats[pi].lo_len > 0u) {
                        seat_lo_alloc[num_players] = (char *)malloc(pseats[pi].lo_len + 1u);
                        if (seat_lo_alloc[num_players]) {
                            memcpy(seat_lo_alloc[num_players], pseats[pi].lo_ptr, pseats[pi].lo_len);
                            seat_lo_alloc[num_players][pseats[pi].lo_len] = '\0';
                            seat_lo[num_players] = seat_lo_alloc[num_players];
                        }
                    }
                    if (pseats[pi].op_ptr && pseats[pi].op_len > 0u) {
                        seat_op_alloc[num_players] = (char *)malloc(pseats[pi].op_len + 1u);
                        if (seat_op_alloc[num_players]) {
                            memcpy(seat_op_alloc[num_players], pseats[pi].op_ptr, pseats[pi].op_len);
                            seat_op_alloc[num_players][pseats[pi].op_len] = '\0';
                            seat_op[num_players] = seat_op_alloc[num_players];
                        }
                    }
                    if (pseats[pi].no_ptr && pseats[pi].no_len > 0u) {
                        seat_no_alloc[num_players] = (char *)malloc(pseats[pi].no_len + 1u);
                        if (seat_no_alloc[num_players]) {
                            memcpy(seat_no_alloc[num_players], pseats[pi].no_ptr, pseats[pi].no_len);
                            seat_no_alloc[num_players][pseats[pi].no_len] = '\0';
                            seat_no[num_players] = seat_no_alloc[num_players];
                        }
                    }
                    if (pseats[pi].dy_ptr && pseats[pi].dy_len > 0u) {
                        seat_dy_alloc[num_players] = (char *)malloc(pseats[pi].dy_len + 1u);
                        if (seat_dy_alloc[num_players]) {
                            memcpy(seat_dy_alloc[num_players], pseats[pi].dy_ptr, pseats[pi].dy_len);
                            seat_dy_alloc[num_players][pseats[pi].dy_len] = '\0';
                            seat_dy[num_players] = seat_dy_alloc[num_players];
                        }
                    }
                    if (pseats[pi].sk_ptr && pseats[pi].sk_len > 0u) {
                        seat_sk_alloc[num_players] = (char *)malloc(pseats[pi].sk_len + 1u);
                        if (seat_sk_alloc[num_players]) {
                            memcpy(seat_sk_alloc[num_players], pseats[pi].sk_ptr, pseats[pi].sk_len);
                            seat_sk_alloc[num_players][pseats[pi].sk_len] = '\0';
                            seat_sk[num_players] = seat_sk_alloc[num_players];
                        }
                    }
                    break;
                }
            }
        }
        num_players++;
    }

    ShLiveMatchConfig lcfg;
    sh_live_match_config_default(&lcfg);
    lcfg.match_id = match_id;
    uint32_t seed = (uint32_t)((uint64_t)now_ms ^ ((uint64_t)match_id * UINT64_C(2654435761)));
    lcfg.seed = seed ? seed : 1u;
    lcfg.num_players = num_players;
    lcfg.player_ids = player_ids;
    lcfg.is_bot_flags = is_bot_flags;
    lcfg.seat_loadout_json   = seat_lo;
    lcfg.seat_ops_json       = seat_op;
    lcfg.seat_not_owned_json = seat_no;
    lcfg.seat_diy_json       = seat_dy;
    lcfg.seat_skins_json     = seat_sk;
    lcfg.seat_bot_bands      = seat_bb;
    lcfg.battle_pool = srv->battle_pool;
    lcfg.state_delta = srv->delta;
    char prep_ver[64] = "";
    (void)js_get_string(body, body_len, "version", prep_ver, sizeof(prep_ver));
    srv_apply_version_to_lcfg(srv, &lcfg, prep_ver, match_id);
    bool prep_ai_last = false, prep_solo_unlim = false;
    (void)js_get_bool(body, body_len, "aiPicksLast", &prep_ai_last);
    (void)js_get_bool(body, body_len, "soloUnlimited", &prep_solo_unlim);
    lcfg.ai_picks_last = prep_ai_last;
    lcfg.is_test = (r->test != 0u) || ((r->exp_flags & SH_EXP_CONSOLE) != 0u);
    lcfg.exp_flags = r->exp_flags;
    lcfg.room_capacity = r->capacity;
    lcfg.enemy_hp_mul_x100 = r->enemy_hp_mul_x100;
    lcfg.enemy_atk_mul_x100 = r->enemy_atk_mul_x100;
    lcfg.enemy_hp_plan_len = r->enemy_hp_plan_len;
    if (r->enemy_hp_plan_len > 0u) {
        memcpy(lcfg.enemy_hp_plan, r->enemy_hp_plan,
               (size_t)r->enemy_hp_plan_len * sizeof(ShEnemyHpSeg));
    }
    lcfg.opkit_registry = srv->opkit_registry;
    lcfg.start_ms = now_ms;
    lcfg.difficulty = diff_to_str(r->difficulty);
    lcfg.mode_id = (r->mode_id[0] != '\0')
                       ? r->mode_id
                       : sh_lobby_mode_id(r->mode, r->difficulty);
    {
        const char *vs = r->version_str[0] ? r->version_str : SH_DEFAULT_VERSION_ID;
        bool is_act1 = (strncmp(vs, "act1autochess", 13u) == 0);
        bool is_act3 = (strncmp(vs, "act3autochess", 13u) == 0);
        if (r->difficulty == SH_DIFF_FUNNY && r->mode == SH_ROOM_SOLO && !is_act1) {
            lcfg.max_rounds = 9;
        } else {
            lcfg.max_rounds = 14;
        }
        lcfg.boss_round = lcfg.max_rounds;
        if (r->difficulty == SH_DIFF_FUNNY || (is_act3 && r->mode == SH_ROOM_SOLO)) {
            lcfg.hidden_round = 0;
        } else {
            lcfg.hidden_round = lcfg.max_rounds + 1;
        }
    }
    double prep_ts = srv->cfg.timer_scale;
    const uint8_t *tsv = NULL;
    size_t tsl = 0u;
    if (js_find_field(body, body_len, "timerScale", &tsv, &tsl) && tsv && tsl > 0u && tsl < 32u) {
        char tsbuf[32];
        memcpy(tsbuf, tsv, tsl);
        tsbuf[tsl] = '\0';
        double parsed_ts = strtod(tsbuf, NULL);
        if (parsed_ts > 0.0 && parsed_ts <= 10.0) prep_ts = parsed_ts;
    }
    if (r->mode == SH_ROOM_SOLO && prep_solo_unlim) {
        lcfg.prep_ms = 86400000;
    } else if (prep_ts > 0.0 && prep_ts != 1.0) {
        int64_t ic = (int64_t)((double)lcfg.info_check_ms * prep_ts);
        int64_t bd = (int64_t)((double)lcfg.band_draft_ms * prep_ts);
        int64_t cc = (int64_t)((double)lcfg.custom_check_ms * prep_ts);
        int64_t sd = (int64_t)((double)lcfg.sp_draft_ms * prep_ts);
        int64_t pr = (int64_t)((double)lcfg.prep_ms * prep_ts);
        lcfg.info_check_ms   = (ic >= 100) ? ic : 100;
        lcfg.band_draft_ms   = (bd >= 200) ? bd : 200;
        lcfg.custom_check_ms = (cc >= 200) ? cc : 200;
        lcfg.sp_draft_ms     = (sd >= 200) ? sd : 200;
        lcfg.prep_ms         = (pr >= 300) ? pr : 300;
    }
    int64_t opt_v = 0;
    if (js_get_i64(body, body_len, "maxRounds", &opt_v) && opt_v >= 1 && opt_v <= 20) {
        lcfg.max_rounds = (int32_t)opt_v;
        lcfg.boss_round = (int32_t)opt_v;
    }
    if (js_get_i64(body, body_len, "bossRound", &opt_v) && opt_v >= 0 && opt_v <= lcfg.max_rounds) {
        lcfg.boss_round = (int32_t)opt_v;
    }
    if (js_get_i64(body, body_len, "resultMs", &opt_v) && opt_v >= 50 && opt_v <= 60000) {
        lcfg.result_ms = opt_v;
    }

    ShLiveMatch *lm = sh_live_match_create(&lcfg);
    for (int32_t fi = 0; fi < SH_MAX_PLAYER_CAPACITY; fi++) {
        free(seat_lo_alloc[fi]);
        free(seat_op_alloc[fi]);
        free(seat_no_alloc[fi]);
        free(seat_dy_alloc[fi]);
        free(seat_sk_alloc[fi]);
    }
    if (!lm) {
        (void)sh_lobby_end_match(srv->lobby, room_idx, now_ms);
        sh_lobby_unregister_session(srv->lobby, sidx, now_ms);
        const char *err_b = "{\"ok\":false,\"err\":\"live_match_init_failed\"}";
        send_http_response(srv, idx, 500, "Internal Server Error", "application/json",
                           err_b, strlen(err_b), conn_close_hdr);
        return;
    }

    ShRoomMatch *rm = &srv->room_matches[room_idx];
    memset(rm, 0, sizeof(*rm));
    rm->lm = lm;
    rm->seat_count = num_players;
    rm->room_idx = room_idx;
    rm->prepared = true;
    rm->cluster_bound = false;
    rm->last_cp_phase = SH_PHASE_ENDED;
    rm->last_cp_round = -1;
    for (int32_t ms = 0; ms < num_players; ms++) {
        rm->seat_sessions[ms] = seat_sessions[ms];
        if (seat_sessions[ms] >= 0) {
            const ShSession *ps = sh_lobby_get_session(srv->lobby, seat_sessions[ms]);
            if (ps) sh_live_match_set_player_identity(lm, ms, ps->player_id, ps->name);
        } else if (seat_pid_ov[ms] || seat_name_ov[ms]) {
            sh_live_match_set_player_identity(lm, ms, seat_pid_ov[ms], seat_name_ov[ms]);
        }
    }

    char room_code_str[5];
    sh_room_code_unpack(r->code_key, room_code_str);
    snprintf(rm->ticket_claims.session_id, sizeof(rm->ticket_claims.session_id), "%s", sess_id);
    snprintf(rm->ticket_claims.room_code, sizeof(rm->ticket_claims.room_code), "%s", room_code_str);
    if (!js_get_string(body, body_len, "assignmentId", rm->ticket_claims.assignment_id,
                       sizeof(rm->ticket_claims.assignment_id)) ||
        rm->ticket_claims.assignment_id[0] == '\0') {
        snprintf(rm->ticket_claims.assignment_id, sizeof(rm->ticket_claims.assignment_id),
                 "asgn-%u", match_id);
    }
    snprintf(rm->ticket_claims.node_id, sizeof(rm->ticket_claims.node_id), "%s", srv->node_id);
    snprintf(rm->ticket_claims.role, sizeof(rm->ticket_claims.role), "player");
    snprintf(rm->ticket_claims.build, sizeof(rm->ticket_claims.build), "stronghold-c1");
    rm->ticket_claims.protocol = 1;

    memset(&rm->spec_ticket_claims, 0, sizeof(rm->spec_ticket_claims));
    snprintf(rm->spec_ticket_claims.session_id, sizeof(rm->spec_ticket_claims.session_id), "spectator");
    snprintf(rm->spec_ticket_claims.room_code, sizeof(rm->spec_ticket_claims.room_code), "%s", room_code_str);
    snprintf(rm->spec_ticket_claims.assignment_id, sizeof(rm->spec_ticket_claims.assignment_id), "spec-%u", match_id);
    snprintf(rm->spec_ticket_claims.node_id, sizeof(rm->spec_ticket_claims.node_id), "%s", srv->node_id);
    snprintf(rm->spec_ticket_claims.role, sizeof(rm->spec_ticket_claims.role), "spectator");
    snprintf(rm->spec_ticket_claims.build, sizeof(rm->spec_ticket_claims.build), "stronghold-c1");
    rm->spec_ticket_claims.protocol = 1;
    rm->spec_ticket_valid = true;
    for (uint32_t si = 0u; si < SH_LOBBY_SPECTATORS_CAP; si++) {
        rm->spec_watch_sessions[si] = -1;
        rm->spec_watch_seats[si] = 0;
    }

    char ticket[SH_TICKET_MAX_BYTES + 1u];
    size_t tlen = sh_ticket_sign(
        &srv->ticket_auth, &rm->ticket_claims, now_ms, NULL, ticket, sizeof(ticket));
    if (tlen == 0u) {
        room_match_dispose(srv, room_idx);
        (void)sh_lobby_end_match(srv->lobby, room_idx, now_ms);
        sh_lobby_unregister_session(srv->lobby, sidx, now_ms);
        const char *err_b = "{\"ok\":false,\"err\":\"ticket_sign_failed\"}";
        send_http_response(srv, idx, 500, "Internal Server Error", "application/json",
                           err_b, strlen(err_b), conn_close_hdr);
        return;
    }

    char *resp = (char *)malloc(16384u);
    if (!resp) {
        room_match_dispose(srv, room_idx);
        (void)sh_lobby_end_match(srv->lobby, room_idx, now_ms);
        const char *err_b = "{\"ok\":false,\"err\":\"oom\"}";
        send_http_response(srv, idx, 500, "Internal Server Error", "application/json",
                           err_b, strlen(err_b), conn_close_hdr);
        return;
    }
    size_t rp = (size_t)snprintf(
        resp, 16384u,
        "{\"ok\":true,\"roomIdx\":%d,\"roomCode\":\"%s\",\"matchId\":%u,"
        "\"assignmentId\":\"%s\",\"ticket\":\"%s\"",
        room_idx, room_code_str, match_id, rm->ticket_claims.assignment_id, ticket);

    /* Sign per-seat admission tickets for every human seat (t0..t7) */
    for (int32_t ms = 0; ms < num_players && ms < SH_MAX_PLAYER_CAPACITY; ms++) {
        if (seat_sessions[ms] < 0) continue;
        const ShSession *ps = sh_lobby_get_session(srv->lobby, seat_sessions[ms]);
        ShTicketClaims *sc = &rm->seat_ticket_claims[ms];
        memset(sc, 0, sizeof(*sc));
        snprintf(sc->session_id, sizeof(sc->session_id), "%s", ps ? ps->player_id : sess_id);
        snprintf(sc->room_code, sizeof(sc->room_code), "%s", room_code_str);
        snprintf(sc->assignment_id, sizeof(sc->assignment_id), "asgn-%u-s%d", match_id, ms);
        snprintf(sc->node_id, sizeof(sc->node_id), "%s", srv->node_id);
        snprintf(sc->role, sizeof(sc->role), "player");
        snprintf(sc->build, sizeof(sc->build), "stronghold-c1");
        sc->protocol = 1;
        char sticket[SH_TICKET_MAX_BYTES + 1u];
        if (sh_ticket_sign(&srv->ticket_auth, sc, now_ms, NULL, sticket, sizeof(sticket)) > 0u) {
            rm->seat_ticket_valid[ms] = true;
            if (rp + SH_TICKET_MAX_BYTES + 32u < 16384u) {
                rp += (size_t)snprintf(resp + rp, 16384u - rp, ",\"t%d\":\"%s\"", ms, sticket);
            }
        }
    }
    if (rp + 2u < 16384u) {
        resp[rp++] = '}';
        resp[rp] = '\0';
    }

    srv->active_matches++;
    srv->prepared_matches++;

    send_http_response_ex(srv, idx, 200, "OK", "application/json",
                          "Cache-Control: no-store\r\n",
                          resp, rp, false, conn_close_hdr);
    free(resp);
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

    /* Reject oversized URLs (> 4096 bytes) with 414 URI Too Long */
    if (target_len > 4096u) {
        const char *msg = "URI Too Long\n";
        send_http_response(srv, idx, 414, "URI Too Long", "text/plain", msg, strlen(msg), true);
        return;
    }

    bool is_get  = (method_len == 3u && memcmp(method, "GET", 3u) == 0);
    bool is_head = (method_len == 4u && memcmp(method, "HEAD", 4u) == 0);
    bool is_post = (method_len == 4u && memcmp(method, "POST", 4u) == 0);
    if (!is_get && !is_head && !is_post) {
        send_http_response(srv, idx, 405, "Method Not Allowed", "text/plain",
                           "Method Not Allowed", 18u, true);
        return;
    }

    /* Extract path and query string */
    size_t path_len = target_len;
    const char *query_ptr = NULL;
    size_t query_len = 0u;
    const char *qmark = (const char *)memchr(target, '?', target_len);
    if (qmark) {
        path_len = (size_t)(qmark - target);
        query_ptr = qmark + 1;
        query_len = target_len - path_len - 1u;
    }
    bool has_v_query = false;
    if (query_ptr && query_len >= 2u) {
        if ((query_ptr[0] == 'v' && query_ptr[1] == '=') ||
            memmem(query_ptr, query_len, "&v=", 3u) != NULL) {
            has_v_query = true;
        }
    }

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
    char ws_ext_buf[512];
    size_t ws_ext_len = 0u;
    ws_ext_buf[0] = '\0';
    const char *host_hdr = NULL;
    size_t host_len = 0u;
    const char *origin_hdr = NULL;
    size_t origin_len = 0u;
    const char *sfs_hdr = NULL;
    size_t sfs_len = 0u;
    const char *range_hdr = NULL;
    size_t range_len = 0u;
    const char *inm_hdr = NULL;
    size_t inm_len = 0u;
    const char *cookie_hdr = NULL;
    size_t cookie_len = 0u;
    const char *rpc_scope_hdr = NULL;
    size_t rpc_scope_len = 0u;
    const char *rpc_ts_hdr = NULL;
    size_t rpc_ts_len = 0u;
    const char *rpc_nonce_hdr = NULL;
    size_t rpc_nonce_len = 0u;
    const char *rpc_sig_hdr = NULL;
    size_t rpc_sig_len = 0u;
    const char *link_scope_hdr = NULL;
    size_t link_scope_len = 0u;
    const char *link_ts_hdr = NULL;
    size_t link_ts_len = 0u;
    const char *link_nonce_hdr = NULL;
    size_t link_nonce_len = 0u;
    const char *link_sig_hdr = NULL;
    size_t link_sig_len = 0u;
    const char *link_proof_hdr = NULL;
    size_t link_proof_len = 0u;
    bool has_content_len = false;
    uint64_t content_len = 0u;
    bool bad_content_len = false;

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
            } else if (klen == 24u && strncasecmp(line, "Sec-WebSocket-Extensions", 24u) == 0) {
                if (vlen > 0u && ws_ext_len + vlen + 3u < sizeof(ws_ext_buf)) {
                    if (ws_ext_len > 0u) {
                        ws_ext_buf[ws_ext_len++] = ',';
                        ws_ext_buf[ws_ext_len++] = ' ';
                    }
                    memcpy(ws_ext_buf + ws_ext_len, val, vlen);
                    ws_ext_len += vlen;
                    ws_ext_buf[ws_ext_len] = '\0';
                }
            } else if (klen == 4u && strncasecmp(line, "Host", 4u) == 0) {
                host_hdr = val;
                host_len = vlen;
            } else if (klen == 6u && strncasecmp(line, "Origin", 6u) == 0) {
                origin_hdr = val;
                origin_len = vlen;
            } else if (klen == 14u && strncasecmp(line, "Sec-Fetch-Site", 14u) == 0) {
                sfs_hdr = val;
                sfs_len = vlen;
            } else if (klen == 5u && strncasecmp(line, "Range", 5u) == 0) {
                range_hdr = val;
                range_len = vlen;
            } else if (klen == 13u && strncasecmp(line, "If-None-Match", 13u) == 0) {
                inm_hdr = val;
                inm_len = vlen;
            } else if (klen == 6u && strncasecmp(line, "Cookie", 6u) == 0) {
                cookie_hdr = val;
                cookie_len = vlen;
            } else if (klen == 14u && strncasecmp(line, "Content-Length", 14u) == 0) {
                if (!parse_u64_ascii(val, vlen, &content_len)) {
                    bad_content_len = true;
                }
                has_content_len = true;
            } else if (klen == 23u && strncasecmp(line, "X-Ark-Cluster-Rpc-Scope", 23u) == 0) {
                rpc_scope_hdr = val;
                rpc_scope_len = vlen;
            } else if ((klen == 20u && strncasecmp(line, "X-Ark-Cluster-Rpc-Ts", 20u) == 0) ||
                       (klen == 22u && strncasecmp(line, "X-Ark-Cluster-Rpc-Time", 22u) == 0)) {
                rpc_ts_hdr = val;
                rpc_ts_len = vlen;
            } else if (klen == 23u && strncasecmp(line, "X-Ark-Cluster-Rpc-Nonce", 23u) == 0) {
                rpc_nonce_hdr = val;
                rpc_nonce_len = vlen;
            } else if ((klen == 21u && strncasecmp(line, "X-Ark-Cluster-Rpc-Sig", 21u) == 0) ||
                       (klen == 27u && strncasecmp(line, "X-Ark-Cluster-Rpc-Signature", 27u) == 0)) {
                rpc_sig_hdr = val;
                rpc_sig_len = vlen;
            } else if (klen == 24u && strncasecmp(line, "X-Ark-Cluster-Link-Scope", 24u) == 0) {
                link_scope_hdr = val;
                link_scope_len = vlen;
            } else if ((klen == 21u && strncasecmp(line, "X-Ark-Cluster-Link-Ts", 21u) == 0) ||
                       (klen == 23u && strncasecmp(line, "X-Ark-Cluster-Link-Time", 23u) == 0)) {
                link_ts_hdr = val;
                link_ts_len = vlen;
            } else if (klen == 24u && strncasecmp(line, "X-Ark-Cluster-Link-Nonce", 24u) == 0) {
                link_nonce_hdr = val;
                link_nonce_len = vlen;
            } else if ((klen == 22u && strncasecmp(line, "X-Ark-Cluster-Link-Sig", 22u) == 0) ||
                       (klen == 28u && strncasecmp(line, "X-Ark-Cluster-Link-Signature", 28u) == 0)) {
                link_sig_hdr = val;
                link_sig_len = vlen;
            } else if (klen == 24u && strncasecmp(line, "X-Ark-Cluster-Link-Proof", 24u) == 0) {
                link_proof_hdr = val;
                link_proof_len = vlen;
            }
        }
        line = next + 2;
    }

    /* Decode & validate URL path (rejecting traversal '..' with 404 for /packs/, 403 otherwise) */
    char clean_path[PATH_MAX];
    if (!sanitize_url_path(target, path_len, clean_path, sizeof(clean_path))) {
        size_t rem = c->rx_len - hdr_total;
        if (rem > 0u) memmove(c->rx_buf, c->rx_buf + hdr_total, rem);
        c->rx_len = rem;
        if (path_len >= 7u && memcmp(target, "/packs/", 7u) == 0) {
            const char *nf = "Not Found\n";
            send_http_response(srv, idx, 404, "Not Found", "text/plain; charset=utf-8",
                               is_head ? NULL : nf, strlen(nf), true);
        } else {
            const char *fb = "{\"error\":\"forbidden\"}";
            send_http_response(srv, idx, 403, "Forbidden", "application/json",
                               is_head ? NULL : fb, strlen(fb), true);
        }
        return;
    }
    size_t clean_len = strlen(clean_path);

    /* Reject /studio unconditionally with 404 */
    if ((clean_len == 7u && memcmp(clean_path, "/studio", 7u) == 0) ||
        (clean_len > 7u && memcmp(clean_path, "/studio/", 8u) == 0)) {
        size_t rem = c->rx_len - hdr_total;
        if (rem > 0u) memmove(c->rx_buf, c->rx_buf + hdr_total, rem);
        c->rx_len = rem;
        const char *nf = "Not Found\n";
        send_http_response(srv, idx, 404, "Not Found", "text/plain; charset=utf-8",
                           is_head ? NULL : nf, strlen(nf), conn_close_hdr);
        return;
    }

    /* ---- 1. WebSocket upgrade: /ws (or /_release/.../ws), /_cluster/game, or /_cluster/link ---- */
    bool is_ws_path = (clean_len == 3u && memcmp(clean_path, "/ws", 3u) == 0) ||
                      (clean_len > 3u && memcmp(clean_path + clean_len - 3u, "/ws", 3u) == 0);
    bool is_cluster_game = (clean_len == 14u && memcmp(clean_path, "/_cluster/game", 14u) == 0);
    bool is_cluster_path = (clean_len == 14u && memcmp(clean_path, "/_cluster/link", 14u) == 0);

    if ((is_ws_path && srv->cfg.role == SH_ROLE_GAME_NODE) ||
        (is_cluster_game && srv->cfg.role != SH_ROLE_GAME_NODE && srv->cfg.role != SH_ROLE_STANDALONE) ||
        (is_cluster_path && srv->cfg.role != SH_ROLE_COORDINATOR && srv->cfg.role != SH_ROLE_STANDALONE)) {
        size_t rem = c->rx_len - hdr_total;
        if (rem > 0u) memmove(c->rx_buf, c->rx_buf + hdr_total, rem);
        c->rx_len = rem;
        const char *nf = "{\"error\":\"not found\"}";
        send_http_response(srv, idx, 404, "Not Found", "application/json",
                           is_head ? NULL : nf, strlen(nf), conn_close_hdr);
        return;
    }

    if (is_ws_path || is_cluster_game || is_cluster_path) {
        srv->stats.http_requests++;
        bool ver_ok = (ws_ver && ws_ver_len == 2u && memcmp(ws_ver, "13", 2u) == 0);
        char accept_key[29];
        if (!is_get || !has_upgrade_ws || !has_conn_upgrade || !ver_ok ||
            !sh_ws_compute_accept(ws_key, ws_key_len, accept_key)) {
            const char *bad = "Invalid WebSocket Upgrade\n";
            send_http_response(srv, idx, 400, "Bad Request", "text/plain", bad, strlen(bad), true);
            return;
        }

        int64_t now_ms = srv_now_ms();
        char link_resp_proof[65];
        link_resp_proof[0] = '\0';

        if (is_cluster_path) {
            if (!srv->has_cluster_auth) {
                const char *fb = "{\"error\":\"cluster secret not configured\"}";
                send_http_response(srv, idx, 403, "Forbidden", "application/json", fb, strlen(fb), true);
                return;
            }
            bool link_ok = false;
            if (link_sig_hdr && link_sig_len > 0u) {
                ShRpcHeaders lhdrs;
                memset(&lhdrs, 0, sizeof(lhdrs));
                if (link_scope_hdr && link_scope_len > 0u) {
                    copy_hdr_val(link_scope_hdr, link_scope_len, lhdrs.scope, sizeof(lhdrs.scope));
                } else {
                    snprintf(lhdrs.scope, sizeof(lhdrs.scope), "%s", srv->link_auth.scope);
                }
                copy_hdr_val(link_ts_hdr, link_ts_len, lhdrs.time_str, sizeof(lhdrs.time_str));
                copy_hdr_val(link_nonce_hdr, link_nonce_len, lhdrs.nonce, sizeof(lhdrs.nonce));
                copy_hdr_val(link_sig_hdr, link_sig_len, lhdrs.signature, sizeof(lhdrs.signature));
                char accepted_nonce[33];
                if (sh_link_verify(&srv->link_auth, &lhdrs, now_ms, accepted_nonce)) {
                    (void)sh_link_proof(&srv->link_auth, accepted_nonce, link_resp_proof);
                    link_ok = true;
                }
            } else if (link_proof_hdr && link_proof_len > 0u && link_nonce_hdr && link_nonce_len > 0u) {
                char nonce_s[33], proof_s[65];
                copy_hdr_val(link_nonce_hdr, link_nonce_len, nonce_s, sizeof(nonce_s));
                copy_hdr_val(link_proof_hdr, link_proof_len, proof_s, sizeof(proof_s));
                if (sh_link_verify_proof(&srv->link_auth, nonce_s, proof_s)) {
                    uint8_t nbytes[16];
                    size_t ndec = 0u;
                    if (sh_hex_decode_lower(nonce_s, strlen(nonce_s), nbytes, sizeof(nbytes), &ndec) &&
                        ndec == 16u &&
                        sh_nonce_cache_check_and_insert(
                            &srv->link_auth.nonces, nbytes, now_ms, now_ms + srv->link_auth.max_age_ms)) {
                        memcpy(link_resp_proof, proof_s, sizeof(link_resp_proof));
                        link_ok = true;
                    }
                }
            }
            if (!link_ok) {
                const char *unauth = "{\"error\":\"unauthorized\"}";
                send_http_response(srv, idx, 401, "Unauthorized", "application/json",
                                   unauth, strlen(unauth), true);
                return;
            }
        }

        /* Extract or issue signed identity cookie on /ws for match receipts */
        bool has_id_sub = false;
        bool id_fresh = false;
        char id_sub[23];
        char id_tok[SH_IDENTITY_MAX_LEN + 1u];
        id_sub[0] = '\0';
        id_tok[0] = '\0';
        if (is_ws_path) {
            if (cookie_hdr && cookie_len > 0u) {
                char ctok[SH_IDENTITY_MAX_LEN + 1u];
                if (parse_cookie_value(cookie_hdr, cookie_len, "sp_id", ctok, sizeof(ctok)) ||
                    parse_cookie_value(cookie_hdr, cookie_len, "sh_id", ctok, sizeof(ctok))) {
                    ShIdentity vid;
                    if (sh_identity_verify(&srv->id_ring, ctok, strlen(ctok), now_ms, &vid)) {
                        memcpy(id_sub, vid.sub, 23u);
                        snprintf(id_tok, sizeof(id_tok), "%s", ctok);
                        has_id_sub = true;
                    }
                }
            }
            if (!has_id_sub && srv->id_ring.count > 0u) {
                ShIdentity nid;
                if (sh_identity_issue(&srv->id_ring, NULL, now_ms, NULL, &nid)) {
                    memcpy(id_sub, nid.sub, 23u);
                    snprintf(id_tok, sizeof(id_tok), "%s", nid.token);
                    has_id_sub = true;
                    id_fresh = true;
                    srv->id_issued_cnt++;
                }
            }
        }

        bool use_lanes = false;
        char sel_proto[SH_SERVER_SUBPROTO_MAX];
        bool has_sel_proto = negotiate_ws_subprotocol(
            ws_proto, ws_proto_len, sel_proto, sizeof(sel_proto), &use_lanes);

        bool deflate_ok = false;
        ShWsDeflateOffer deflate_offer;
        memset(&deflate_offer, 0, sizeof(deflate_offer));
        char ext_resp[256];
        ext_resp[0] = '\0';
        if ((is_ws_path || is_cluster_game) && srv->cfg.ws_compression && ws_ext_len > 0u) {
            if (sh_ws_deflate_negotiate(ws_ext_buf, true, &deflate_offer, ext_resp, sizeof(ext_resp))) {
                if (srv_get_deflate_ctx(srv, deflate_offer.server_max_window_bits) != NULL) {
                    deflate_ok = true;
                }
            }
        }

        char resp[1024];
        int rlen = snprintf(
            resp, sizeof(resp),
            "HTTP/1.1 101 Switching Protocols\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            "Sec-WebSocket-Accept: %s\r\n",
            accept_key);
        if (rlen <= 0 || (size_t)rlen >= sizeof(resp)) {
            conn_close(srv, idx);
            return;
        }
        if (link_resp_proof[0] != '\0') {
            int n = snprintf(resp + rlen, sizeof(resp) - (size_t)rlen,
                             "X-Ark-Cluster-Link-Proof: %s\r\n", link_resp_proof);
            if (n <= 0 || (size_t)(rlen + n) >= sizeof(resp)) { conn_close(srv, idx); return; }
            rlen += n;
        }
        if (has_sel_proto) {
            int n = snprintf(resp + rlen, sizeof(resp) - (size_t)rlen,
                             "Sec-WebSocket-Protocol: %s\r\n", sel_proto);
            if (n <= 0 || (size_t)(rlen + n) >= sizeof(resp)) { conn_close(srv, idx); return; }
            rlen += n;
        }
        if (deflate_ok) {
            int n = snprintf(resp + rlen, sizeof(resp) - (size_t)rlen,
                             "Sec-WebSocket-Extensions: %s\r\n", ext_resp);
            if (n <= 0 || (size_t)(rlen + n) >= sizeof(resp)) { conn_close(srv, idx); return; }
            rlen += n;
        }
        if (id_fresh && id_tok[0] != '\0') {
            int n = snprintf(resp + rlen, sizeof(resp) - (size_t)rlen,
                             "Set-Cookie: sp_id=%s; Path=/; Max-Age=34560000; HttpOnly; SameSite=Lax\r\n",
                             id_tok);
            if (n <= 0 || (size_t)(rlen + n) >= sizeof(resp)) { conn_close(srv, idx); return; }
            rlen += n;
        }
        if ((size_t)rlen + 2u >= sizeof(resp)) {
            conn_close(srv, idx);
            return;
        }
        resp[rlen++] = '\r';
        resp[rlen++] = '\n';

        /* Consume HTTP header bytes, preserving any pipelined WS bytes */
        size_t rem = c->rx_len - hdr_total;
        if (rem > 0u) memmove(c->rx_buf, c->rx_buf + hdr_total, rem);
        c->rx_len = rem;

        c->state = is_cluster_path ? SH_CONN_CLUSTER : SH_CONN_WS;
        c->is_cluster_game = is_cluster_game;
        c->has_identity = has_id_sub;
        c->identity_fresh = id_fresh;
        if (has_id_sub) {
            memcpy(c->identity_sub, id_sub, 23u);
            snprintf(c->identity_tok, sizeof(c->identity_tok), "%s", id_tok);
        } else {
            c->identity_tok[0] = '\0';
        }
        c->last_netq_ms = -1000000;
        c->alive = true;
        c->close_after_tx = false;
        c->deflate_enabled = deflate_ok;
        c->deflate_srv_wb = deflate_ok ? deflate_offer.server_max_window_bits : SH_DEFLATE_MAX_WINDOW_BITS;
        if (has_sel_proto) {
            snprintf(c->subprotocol, sizeof(c->subprotocol), "%s", sel_proto);
        }
        conn_rl_init(srv, c, now_ms);

        if ((is_ws_path || is_cluster_game) && use_lanes) {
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
        /* Ingress: open a virtual session on coordinator over /_cluster/link */
        if (is_ws_path && srv->cfg.role == SH_ROLE_INGRESS && srv->coord_host[0]) {
            srv_ingress_ensure_coord_link(srv, now_ms);
            if (srv->coord_link_idx < 0 || !srv->conns[srv->coord_link_idx].active) {
                conn_send_ws_close(srv, idx, 1013u, "coordinator unavailable");
                conn_close(srv, idx);
                return;
            }
            char orig_s[256] = "";
            if (origin_hdr && origin_len > 0u) copy_hdr_val(origin_hdr, origin_len, orig_s, sizeof(orig_s));
            char raw_id[SH_IDENTITY_MAX_LEN + 1u] = "";
            if (cookie_hdr && cookie_len > 0u) {
                if (!parse_cookie_value(cookie_hdr, cookie_len, "sp_id", raw_id, sizeof(raw_id))) {
                    (void)parse_cookie_value(cookie_hdr, cookie_len, "sh_id", raw_id, sizeof(raw_id));
                }
            }
            if (!raw_id[0] && id_tok[0]) snprintf(raw_id, sizeof(raw_id), "%s", id_tok);
            const char *open_proto = (strncmp(orig_s, "https://", 8u) == 0) ? "https" : "http";
            uint8_t obuf[1024];
            size_t olen = sh_link_encode_open(
                obuf, sizeof(obuf), c->conn_id,
                c->remote_ip[0] ? c->remote_ip : "127.0.0.1",
                orig_s, open_proto, raw_id[0] ? raw_id : NULL);
            if (olen > 0u) {
                (void)conn_send_ws_frame(srv, srv->coord_link_idx, SH_WS_OP_BIN, obuf, olen, false);
            }
        }
        if (c->active && c->rx_len > 0u) {
            conn_process_ws(srv, idx);
        }
        return;
    }

    /* ---- 2. POST Routes: /_cluster/rpc, /_cluster/rpc/prepare, /api/identity ---- */
    if (is_post) {
        bool is_rpc = (clean_len == 13u && memcmp(clean_path, "/_cluster/rpc", 13u) == 0);
        bool is_rpc_prepare = (clean_len == 21u && memcmp(clean_path, "/_cluster/rpc/prepare", 21u) == 0);
        bool is_identity = (clean_len == 13u && memcmp(clean_path, "/api/identity", 13u) == 0);

        if (is_rpc || is_rpc_prepare) {
            bool role_ok = is_rpc
                               ? (srv->cfg.role == SH_ROLE_COORDINATOR ||
                                  srv->cfg.role == SH_ROLE_GAME_NODE ||
                                  srv->cfg.role == SH_ROLE_STANDALONE)
                               : (srv->cfg.role == SH_ROLE_GAME_NODE ||
                                  srv->cfg.role == SH_ROLE_STANDALONE);
            if (!role_ok) {
                size_t rem = c->rx_len - hdr_total;
                if (rem > 0u) memmove(c->rx_buf, c->rx_buf + hdr_total, rem);
                c->rx_len = rem;
                const char *nf = "{\"error\":\"not found\"}";
                send_http_response(srv, idx, 404, "Not Found", "application/json", nf, strlen(nf), true);
                return;
            }
            if (!srv->has_cluster_auth) {
                size_t rem = c->rx_len - hdr_total;
                if (rem > 0u) memmove(c->rx_buf, c->rx_buf + hdr_total, rem);
                c->rx_len = rem;
                const char *fb = "{\"ok\":false,\"err\":\"cluster_secret_not_configured\"}";
                send_http_response(srv, idx, 403, "Forbidden", "application/json", fb, strlen(fb), true);
                return;
            }
            if (bad_content_len) {
                send_http_response(srv, idx, 400, "Bad Request", "text/plain", "Bad Content-Length", 18u, true);
                return;
            }
            size_t max_body = is_rpc_prepare ? SH_RPC_PREPARE_MAX_BYTES : SH_RPC_MAX_BYTES;
            if (content_len > max_body) {
                send_http_response(srv, idx, 413, "Payload Too Large", "text/plain", "Payload Too Large", 17u, true);
                return;
            }
            size_t need_total = hdr_total + (size_t)content_len;
            if (c->rx_len < need_total) {
                c->http_max_rx = need_total + 64u;
                if (!rx_buf_ensure(srv, c, need_total - c->rx_len)) {
                    send_http_response(srv, idx, 500, "Internal Server Error", "text/plain", "OOM", 3u, true);
                }
                return;
            }

            srv->stats.http_requests++;

            ShRpcHeaders rhdrs;
            memset(&rhdrs, 0, sizeof(rhdrs));
            if (rpc_scope_hdr && rpc_scope_len > 0u) {
                copy_hdr_val(rpc_scope_hdr, rpc_scope_len, rhdrs.scope, sizeof(rhdrs.scope));
            } else {
                snprintf(rhdrs.scope, sizeof(rhdrs.scope), "%s", srv->rpc_auth.scope);
            }
            copy_hdr_val(rpc_ts_hdr, rpc_ts_len, rhdrs.time_str, sizeof(rhdrs.time_str));
            copy_hdr_val(rpc_nonce_hdr, rpc_nonce_len, rhdrs.nonce, sizeof(rhdrs.nonce));
            copy_hdr_val(rpc_sig_hdr, rpc_sig_len, rhdrs.signature, sizeof(rhdrs.signature));

            size_t body_len = (size_t)content_len;
            uint8_t *body_copy = (uint8_t *)malloc(body_len + 1u);
            if (!body_copy) {
                send_http_response(srv, idx, 500, "Internal Server Error", "text/plain", "OOM", 3u, true);
                return;
            }
            if (body_len > 0u) {
                memcpy(body_copy, c->rx_buf + hdr_total, body_len);
            }
            body_copy[body_len] = '\0';

            size_t rem = c->rx_len - need_total;
            if (rem > 0u) memmove(c->rx_buf, c->rx_buf + need_total, rem);
            c->rx_len = rem;
            c->http_max_rx = 0u;

            int64_t now_ms = srv_now_ms();
            if (!sh_rpc_verify(&srv->rpc_auth, clean_path, &rhdrs, body_copy, body_len, now_ms)) {
                free(body_copy);
                const char *unauth = "{\"ok\":false,\"err\":\"unauthorized\"}";
                send_http_response(srv, idx, 401, "Unauthorized", "application/json",
                                   unauth, strlen(unauth), conn_close_hdr);
                return;
            }

            if (is_rpc_prepare) {
                srv_handle_cluster_prepare(srv, idx, body_copy, body_len, now_ms, conn_close_hdr);
            } else {
                srv_handle_cluster_rpc(srv, idx, body_copy, body_len, now_ms, conn_close_hdr);
            }
            free(body_copy);
            return;
        }

        if (srv->cfg.role == SH_ROLE_INGRESS || srv->cfg.role == SH_ROLE_GAME_NODE) {
            size_t rem = c->rx_len - hdr_total;
            if (rem > 0u) memmove(c->rx_buf, c->rx_buf + hdr_total, rem);
            c->rx_len = rem;
            const char *nf = "{\"error\":\"not found\"}";
            send_http_response(srv, idx, 404, "Not Found", "application/json", nf, strlen(nf), true);
            return;
        }
        if (!is_identity) {
            size_t rem = c->rx_len - hdr_total;
            if (rem > 0u) memmove(c->rx_buf, c->rx_buf + hdr_total, rem);
            c->rx_len = rem;
            send_http_response(srv, idx, 405, "Method Not Allowed", "text/plain",
                               "Method Not Allowed", 18u, true);
            return;
        }
        if (bad_content_len) {
            send_http_response(srv, idx, 400, "Bad Request", "text/plain", "Bad Content-Length", 18u, true);
            return;
        }
        if (content_len > 1024u) {
            send_http_response(srv, idx, 413, "Payload Too Large", "text/plain", "Payload Too Large", 17u, true);
            return;
        }
        if (c->rx_len < hdr_total + (size_t)content_len) {
            /* Wait for full POST body */
            return;
        }

        srv->stats.http_requests++;

        /* Copy cookie & body before consuming rx_buf */
        char cookie_tok[SH_IDENTITY_MAX_LEN + 1u];
        cookie_tok[0] = '\0';
        if (cookie_hdr && cookie_len > 0u) {
            if (!parse_cookie_value(cookie_hdr, cookie_len, "sp_id", cookie_tok, sizeof(cookie_tok))) {
                (void)parse_cookie_value(cookie_hdr, cookie_len, "sh_id", cookie_tok, sizeof(cookie_tok));
            }
        }

        uint8_t body_buf[1025];
        if (content_len > 0u) {
            memcpy(body_buf, c->rx_buf + hdr_total, (size_t)content_len);
        }
        body_buf[content_len] = '\0';

        bool same_origin = http_check_same_origin(host_hdr, host_len, origin_hdr, origin_len, sfs_hdr, sfs_len);

        size_t total_consumed = hdr_total + (size_t)content_len;
        size_t rem = c->rx_len - total_consumed;
        if (rem > 0u) memmove(c->rx_buf, c->rx_buf + total_consumed, rem);
        c->rx_len = rem;

        if (!same_origin) {
            const char *fb = "{\"error\":\"forbidden\"}";
            send_http_response(srv, idx, 403, "Forbidden", "application/json", fb, strlen(fb), conn_close_hdr);
            return;
        }

        if (has_content_len && content_len > 0u) {
            bool valid_json = false;
            if (sh_utf8_valid(body_buf, (size_t)content_len)) {
                size_t s = js_skip_ws(body_buf, (size_t)content_len, 0u);
                if (s < (size_t)content_len && body_buf[s] == '{') {
                    size_t e = js_skip_value(body_buf, (size_t)content_len, s);
                    if (e != SIZE_MAX && js_skip_ws(body_buf, (size_t)content_len, e) == (size_t)content_len) {
                        valid_json = true;
                    }
                }
            }
            if (!valid_json) {
                const char *bad = "{\"error\":\"invalid json\"}";
                send_http_response(srv, idx, 400, "Bad Request", "application/json", bad, strlen(bad), conn_close_hdr);
                return;
            }
        }

        int64_t now_ms = srv_now_ms();
        ShIdentity prev_id;
        bool has_prev = false;
        bool body_had_token = false;
        if (content_len > 0u) {
            char body_tok[SH_IDENTITY_MAX_LEN + 1u];
            if (js_get_string(body_buf, (size_t)content_len, "token", body_tok, sizeof(body_tok))) {
                body_had_token = true;
                if (body_tok[0] == '\0' ||
                    !sh_identity_verify(&srv->id_ring, body_tok, strlen(body_tok), now_ms, &prev_id)) {
                    const char *bad = "{\"error\":\"invalid token\"}";
                    send_http_response(srv, idx, 400, "Bad Request", "application/json", bad, strlen(bad), conn_close_hdr);
                    return;
                }
                has_prev = true;
            } else if (js_get_string(body_buf, (size_t)content_len, "id", body_tok, sizeof(body_tok))) {
                if (body_tok[0] == '\0' ||
                    !sh_identity_verify(&srv->id_ring, body_tok, strlen(body_tok), now_ms, &prev_id)) {
                    const char *bad = "{\"error\":\"invalid token\"}";
                    send_http_response(srv, idx, 400, "Bad Request", "application/json", bad, strlen(bad), conn_close_hdr);
                    return;
                }
                has_prev = true;
            }
        }
        if (!has_prev && cookie_tok[0] != '\0' &&
            sh_identity_verify(&srv->id_ring, cookie_tok, strlen(cookie_tok), now_ms, &prev_id)) {
            has_prev = true;
        }

        int64_t issue_ms = (has_prev && now_ms <= prev_id.iat) ? (prev_id.iat + 1) : now_ms;
        ShIdentity issued;
        if (!sh_identity_issue(&srv->id_ring, has_prev ? &prev_id : NULL, issue_ms, NULL, &issued)) {
            const char *err_b = "{\"ok\":false,\"err\":\"identity_issue_failed\"}";
            send_http_response(srv, idx, 500, "Internal Server Error", "application/json",
                               err_b, strlen(err_b), conn_close_hdr);
            return;
        }
        srv->id_issued_cnt++;

        char extra_hdrs[512];
        snprintf(extra_hdrs, sizeof(extra_hdrs),
                 "Cache-Control: no-store\r\n"
                 "Set-Cookie: sp_id=%s; Path=/; Max-Age=34560000; HttpOnly; SameSite=Lax\r\n",
                 issued.token);
        if (body_had_token) {
            send_http_response_ex(srv, idx, 204, "No Content", "application/json",
                                  extra_hdrs, NULL, 0u, false, conn_close_hdr);
        } else {
            char body_resp[512];
            int bn = snprintf(body_resp, sizeof(body_resp),
                              "{\"ok\":true,\"token\":\"%s\",\"id\":\"%s\",\"sub\":\"%s\"}",
                              issued.token, issued.token, issued.sub);
            send_http_response_ex(srv, idx, 200, "OK", "application/json",
                                  extra_hdrs, body_resp, (size_t)bn, false, conn_close_hdr);
        }
        return;
    }

    /* Copy Range, If-None-Match & Cookie headers before consuming rx_buf */
    char saved_cookie[SH_IDENTITY_MAX_LEN + 64u];
    saved_cookie[0] = '\0';
    if (cookie_hdr && cookie_len > 0u) {
        if (!parse_cookie_value(cookie_hdr, cookie_len, "sp_id", saved_cookie, sizeof(saved_cookie))) {
            (void)parse_cookie_value(cookie_hdr, cookie_len, "sh_id", saved_cookie, sizeof(saved_cookie));
        }
    }
    char saved_range[128];
    size_t saved_range_len = 0u;
    if (range_hdr && range_len > 0u && range_len < sizeof(saved_range)) {
        memcpy(saved_range, range_hdr, range_len);
        saved_range[range_len] = '\0';
        saved_range_len = range_len;
    }
    char saved_inm[128];
    size_t saved_inm_len = 0u;
    if (inm_hdr && inm_len > 0u && inm_len < sizeof(saved_inm)) {
        memcpy(saved_inm, inm_hdr, inm_len);
        saved_inm[inm_len] = '\0';
        saved_inm_len = inm_len;
    }

    /* Consume HTTP header bytes for GET / HEAD requests */
    size_t rem = c->rx_len - hdr_total;
    if (rem > 0u) memmove(c->rx_buf, c->rx_buf + hdr_total, rem);
    c->rx_len = rem;

    srv->stats.http_requests++;

    /* ---- 5. GET/HEAD /healthz ---- */
    if (clean_len == 8u && memcmp(clean_path, "/healthz", 8u) == 0) {
        if (!srv->cfg.allow_healthz_on_all_roles &&
            (srv->cfg.role == SH_ROLE_INGRESS || srv->cfg.role == SH_ROLE_GAME_NODE)) {
            const char *nf = "{\"error\":\"not found\"}";
            send_http_response(srv, idx, 404, "Not Found", "application/json",
                               is_head ? NULL : nf, strlen(nf), conn_close_hdr);
            return;
        }
        ShServerStats st;
        sh_server_get_stats(srv, &st);
        int64_t up_sec = st.uptime_ms / 1000;
        bool maint = srv->has_online_limit && srv->online_limit.values.maintenance;
        int32_t max_online = srv->has_online_limit ? srv->online_limit.values.limit : 0;
        const char *btag = (srv->cfg.build_tag && srv->cfg.build_tag[0]) ? srv->cfg.build_tag : "stronghold-c1";
        const char *van_cs = srv->versions ? sh_versions_vanilla_cs(srv->versions) : SH_LOBBY_VANILLA_CS;
        char ver_hfrag[512];
        ver_hfrag[0] = '\0';
        if (srv->versions && sh_versions_has_non_default(srv->versions)) {
            uint32_t ver_matches = 0u;
            for (uint32_t mi = 0; mi < srv->room_match_cap; mi++) {
                if (!srv->room_matches[mi].lm && !srv->room_matches[mi].remote_match) continue;
                const ShRoom *mr = sh_lobby_get_room(srv->lobby, (int32_t)mi);
                if (mr && mr->version_str[0] && strcmp(mr->version_str, SH_LOBBY_DEFAULT_VERSION) != 0) {
                    ver_matches++;
                }
            }
            char vobj[480];
            if (sh_versions_emit_health_obj(srv->versions, ver_matches, vobj, sizeof(vobj)) > 0) {
                snprintf(ver_hfrag, sizeof(ver_hfrag), ",\"versions\":%s", vobj);
            }
        }
        /* Build netq JSON fragment */
        char netq_frag[1024];
        {
            size_t np = 0u;
            np += (size_t)snprintf(netq_frag + np, sizeof(netq_frag) - np,
                                   ",\"netq\":{\"reports\":%u,\"groups\":[", srv->netq_reports);
            for (uint32_t gi = 0u; gi < srv->netq_group_count && np + 128u < sizeof(netq_frag); gi++) {
                const ShNetQGroup *g = &srv->netq_groups[gi];
                np += (size_t)snprintf(netq_frag + np, sizeof(netq_frag) - np,
                                       "%s{\"isp\":\"%s\",\"device\":\"%s\",\"lanes\":%u,\"seconds\":%u,\"reports\":%u}",
                                       gi ? "," : "", g->isp, g->device, (unsigned)g->lanes, g->seconds, g->reports);
            }
            snprintf(netq_frag + np, sizeof(netq_frag) - np, "]}");
        }
        /* Build cluster status fragment when running as coordinator */
        char cluster_frag[512];
        cluster_frag[0] = '\0';
        if (srv->cfg.role == SH_ROLE_COORDINATOR) {
            uint32_t gn_healthy = 0u;
            for (uint32_t gi = 0u; gi < srv->game_node_count; gi++) {
                if (srv->game_nodes[gi].healthy) gn_healthy++;
            }
            snprintf(cluster_frag, sizeof(cluster_frag),
                     ",\"cluster\":{\"ingressLinks\":%u,\"gameNodesTotal\":%u,"
                     "\"gameNodesHealthy\":%u,\"remoteMatches\":%u}",
                     st.cluster_conns, srv->game_node_count, gn_healthy, srv->remote_matches);
        }
        char body[4608];
        int n = snprintf(
            body, sizeof(body),
            "{\"ok\":true,\"version\":1,\"app\":\"0.4.1\",\"role\":\"%s\",\"nodeId\":\"%s\","
            "\"uptimeSec\":%lld,\"uptimeMs\":%lld,\"build\":\"%s\","
            "\"content\":{\"vanilla\":\"%s\",\"sets\":0}%s%s,"
            "\"engine\":\"stronghold-engine-c\","
            "\"sockets\":%u,\"sessions\":%u,\"online\":%u,\"queued\":%u,"
            "\"rooms\":%u,\"matches\":%u,\"humans\":%u,\"bots\":0,\"spectators\":0,"
            "\"maxRooms\":0,\"activeConns\":%u,\"active_matches\":%u,"
            "\"maintenance\":%s,\"maxOnline\":%d,"
            "\"limits\":{\"limit\":%d,\"maintenance\":%u},"
            "\"reconnect\":{\"hello\":{\"resumed\":%u,\"fresh\":%u,\"unknownToken\":%u,\"inUse\":%u},"
            "\"matchSeats\":{\"afkOnline\":%u,\"afkOffline\":%u,\"kicked\":%u,\"expired\":%u}}%s,"
            "\"receipts\":{\"identity\":{\"keys\":\"%s\",\"issued\":%u},"
            "\"receipts\":{\"keys\":\"%s\",\"issued\":%u}},"
            "\"combat\":{\"backend\":\"c23\",\"workers\":%u},"
            "\"trial\":{\"backend\":\"c23\",\"workers\":%u},"
            "\"data_loaded\":%s,\"dataLoaded\":%s,\"persistBackend\":\"%s\","
            "\"stages\":%u,\"chess\":%u}",
            srv_role_str(srv->cfg.role), srv->node_id,
            (long long)up_sec, (long long)st.uptime_ms, btag,
            van_cs, ver_hfrag, cluster_frag,
            st.ws_conns, st.online, st.online, st.queue_entries,
            st.rooms, st.active_matches, st.active_matches,
            st.active_conns, st.active_matches,
            maint ? "true" : "false", (int)max_online,
            (int)max_online, maint ? 1u : 0u,
            srv->hello_resumed, srv->hello_fresh, srv->hello_unknown_token, srv->hello_in_use,
            srv->dep_afk_online, srv->dep_afk_offline, srv->dep_kicked, srv->dep_expired,
            netq_frag,
            srv->id_keys_from_file ? "file" : "ephemeral", srv->id_issued_cnt,
            srv->rc_keys_from_file ? "file" : "ephemeral", srv->rc_issued_cnt,
            srv->cfg.worker_threads ? srv->cfg.worker_threads : 1u,
            srv->cfg.worker_threads ? srv->cfg.worker_threads : 1u,
            st.data_loaded ? "true" : "false", st.data_loaded ? "true" : "false",
            srv_persist_backend_str(srv),
            st.stages, st.chess);
        send_http_response_ex(srv, idx, 200, "OK", "application/json",
                              "Cache-Control: no-store\r\n",
                              is_head ? NULL : body, (size_t)n, false, conn_close_hdr);
        return;
    }

    /* ---- 6. GET/HEAD /metrics ---- */
    if (clean_len == 8u && memcmp(clean_path, "/metrics", 8u) == 0) {
        ShServerStats st;
        sh_server_get_stats(srv, &st);
        char body[1536];
        int n = snprintf(
            body, sizeof(body),
            "{\"online\":%u,\"rooms\":%u,\"listedRooms\":%u,\"queueEntries\":%u,"
            "\"active_matches\":%u,\"data_loaded\":%s,\"stages\":%u,\"chess\":%u,"
            "\"activeConns\":%u,\"wsConns\":%u,\"clusterConns\":%u,"
            "\"rx_frames\":%llu,\"tx_frames\":%llu,\"rx_bytes\":%llu,\"tx_bytes\":%llu,"
            "\"dropped_snaps\":%llu,\"rate_drops\":%llu,\"abuse_closes\":%llu,"
            "\"backpressure_closes\":%llu,\"heartbeat_closes\":%llu,"
            "\"http_requests\":%llu,\"static_files_served\":%llu,"
            "\"rss_kb\":%llu,\"uptime_ms\":%lld}",
            st.online, st.rooms, st.listed_rooms, st.queue_entries,
            st.active_matches, st.data_loaded ? "true" : "false", st.stages, st.chess,
            st.active_conns, st.ws_conns, st.cluster_conns,
            (unsigned long long)st.rx_frames, (unsigned long long)st.tx_frames,
            (unsigned long long)st.rx_bytes, (unsigned long long)st.tx_bytes,
            (unsigned long long)st.dropped_snaps, (unsigned long long)st.rate_drops,
            (unsigned long long)st.abuse_closes, (unsigned long long)st.backpressure_closes,
            (unsigned long long)st.heartbeat_closes, (unsigned long long)st.http_requests,
            (unsigned long long)st.static_files_served, (unsigned long long)st.rss_kb,
            (long long)st.uptime_ms);
        send_http_response_ex(srv, idx, 200, "OK", "application/json",
                              "Cache-Control: no-store\r\n",
                              is_head ? NULL : body, (size_t)n, false, conn_close_hdr);
        return;
    }

    /* Cluster ingress & game-node roles return 404 for all non-cluster HTTP routes */
    if (srv->cfg.role == SH_ROLE_INGRESS || srv->cfg.role == SH_ROLE_GAME_NODE) {
        const char *nf = "{\"error\":\"not found\"}";
        send_http_response(srv, idx, 404, "Not Found", "application/json",
                           is_head ? NULL : nf, strlen(nf), conn_close_hdr);
        return;
    }

    /* ---- 3. GET/HEAD /client-build ---- */
    if (clean_len == 13u && memcmp(clean_path, "/client-build", 13u) == 0) {
        const char *btag = (srv->cfg.build_tag && srv->cfg.build_tag[0]) ? srv->cfg.build_tag : "stronghold-c1";
        char body[160];
        int bn = snprintf(body, sizeof(body), "{\"build\":\"%s\"}", btag);
        send_http_response_ex(srv, idx, 200, "OK", "application/json",
                              "Cache-Control: no-store\r\n",
                              is_head ? NULL : body, (size_t)(bn > 0 ? bn : 0), false, conn_close_hdr);
        return;
    }

    /* ---- 4. GET/HEAD /code-source.json ---- */
    if (clean_len == 17u && memcmp(clean_path, "/code-source.json", 17u) == 0) {
        static const char body[] = "null";
        send_http_response_ex(srv, idx, 200, "OK", "application/json",
                              "Cache-Control: no-store\r\n",
                              is_head ? NULL : body, sizeof(body) - 1u, false, conn_close_hdr);
        return;
    }

    /* ---- 7. GET/HEAD /packs/index.json & /packs/<id>/<file> ---- */
    if (clean_len == 17u && memcmp(clean_path, "/packs/index.json", 17u) == 0) {
        char pbuf[16384];
        int32_t pn = sh_packs_emit_index_json(
            srv->has_public_root ? srv->public_root : NULL,
            srv->has_packs_root ? srv->packs_root : NULL,
            pbuf, sizeof(pbuf));
        const char *body = (pn > 0) ? pbuf : "{\"version\":1,\"app\":\"0.4.1\",\"packs\":[]}";
        size_t blen = (pn > 0) ? (size_t)pn : strlen(body);
        send_http_response_ex(srv, idx, 200, "OK", "application/json",
                              "Cache-Control: no-store\r\n",
                              is_head ? NULL : body, blen, false, conn_close_hdr);
        return;
    }
    if (clean_len > 7u && memcmp(clean_path, "/packs/", 7u) == 0) {
        bool raw_dotdot = (strstr(clean_path, "..") != NULL);
        const char *rest = clean_path + 7u;
        const char *slash = strchr(rest, '/');
        if (!raw_dotdot && slash && slash > rest && (size_t)(slash - rest) < 64u && slash[1] != '\0' && srv->has_packs_root) {
            char pid[64];
            memcpy(pid, rest, (size_t)(slash - rest));
            pid[slash - rest] = '\0';
            char abs_p[PATH_MAX + 128];
            if (sh_packs_resolve_file(srv->has_public_root ? srv->public_root : NULL,
                                      srv->packs_root, pid, slash + 1, abs_p, sizeof(abs_p))) {
                char rel_p[PATH_MAX];
                int rn = snprintf(rel_p, sizeof(rel_p), "%s/%s", pid, slash + 1);
                if (rn > 0 && (size_t)rn < sizeof(rel_p)) {
                    (void)serve_file_from_root(srv, idx, srv->packs_root, srv->packs_root_len,
                                               rel_p, is_head,
                                               saved_range_len ? saved_range : NULL, saved_range_len,
                                               conn_close_hdr, NULL);
                    return;
                }
            }
        }
        const char *nf = "Not Found\n";
        send_http_response(srv, idx, 404, "Not Found", "text/plain; charset=utf-8",
                           is_head ? NULL : nf, strlen(nf), conn_close_hdr);
        return;
    }

    /* ---- 8. GET/HEAD /plugins/index.json ---- */
    if (clean_len == 19u && memcmp(clean_path, "/plugins/index.json", 19u) == 0) {
        const char *van_cs = srv->versions ? sh_versions_vanilla_cs(srv->versions) : SH_LOBBY_VANILLA_CS;
        char body[256];
        int bn = snprintf(body, sizeof(body),
                          "{\"version\":2,\"app\":\"0.4.1\",\"vanilla\":\"%s\",\"plugins\":[]}",
                          van_cs);
        send_http_response_ex(srv, idx, 200, "OK", "application/json",
                              "Cache-Control: no-store\r\n",
                              is_head ? NULL : body, (size_t)(bn > 0 ? bn : 0), false, conn_close_hdr);
        return;
    }

    /* ---- 8b. GET/HEAD /cs/<cs16>/<rel> (content manifests & official version bounds) ---- */
    if (clean_len >= 4u && memcmp(clean_path, "/cs/", 4u) == 0) {
        const char *p = clean_path + 4u;
        const char *slash = strchr(p, '/');
        if (srv->versions && slash && (size_t)(slash - p) == 16u && slash[1] != '\0') {
            char cs16[17];
            memcpy(cs16, p, 16u);
            cs16[16] = '\0';
            bool hex_ok = true;
            for (int hi = 0; hi < 16; hi++) {
                char hc = cs16[hi];
                if (!((hc >= '0' && hc <= '9') || (hc >= 'a' && hc <= 'f'))) { hex_ok = false; break; }
            }
            const char *rel = slash + 1;
            const uint8_t *cs_body = NULL;
            size_t cs_len = 0u;
            const char *cs_etag = NULL;
            bool cs_imm = false;
            if (hex_ok && rel_path_is_safe(rel) &&
                sh_versions_get_cs_file(srv->versions, cs16, rel, &cs_body, &cs_len, &cs_etag, &cs_imm)) {
                char extra[256];
                snprintf(extra, sizeof(extra),
                         "Cache-Control: %s\r\nETag: %s\r\n",
                         cs_imm ? "public, max-age=31536000, immutable" : "no-cache",
                         cs_etag ? cs_etag : "\"cs\"");
                if (cs_etag && saved_inm_len > 0u && strstr(saved_inm, cs_etag) != NULL) {
                    send_http_response_ex(srv, idx, 304, "Not Modified", "application/json; charset=utf-8",
                                          extra, NULL, 0u, false, conn_close_hdr);
                    return;
                }
                send_http_response_ex(srv, idx, 200, "OK", "application/json; charset=utf-8",
                                      extra, is_head ? NULL : (const char *)cs_body, cs_len,
                                      false, conn_close_hdr);
                return;
            }
        }
        const char *nf = "Not Found\n";
        send_http_response(srv, idx, 404, "Not Found", "text/plain; charset=utf-8",
                           is_head ? NULL : nf, strlen(nf), conn_close_hdr);
        return;
    }

    /* ---- 9. GET/HEAD /data.js ---- */
    if (clean_len == 8u && memcmp(clean_path, "/data.js", 8u) == 0) {
        size_t shim_len = 0u;
        const char *shim = sh_data_shim_js(&shim_len);
        send_http_response_ex(srv, idx, 200, "OK", "text/javascript; charset=utf-8",
                              "Cache-Control: no-cache\r\n",
                              is_head ? NULL : shim, shim_len, false, conn_close_hdr);
        return;
    }

    /* ---- 10. GET/HEAD /CHANGELOG.md ---- */
    if (clean_len == 13u && memcmp(clean_path, "/CHANGELOG.md", 13u) == 0) {
        if (srv->has_repo_root) {
            (void)serve_file_from_root(srv, idx, srv->repo_root, srv->repo_root_len,
                                       "CHANGELOG.md", is_head,
                                       saved_range_len ? saved_range : NULL, saved_range_len,
                                       conn_close_hdr, NULL);
        } else {
            const char *nf = "Not Found\n";
            send_http_response(srv, idx, 404, "Not Found", "text/plain; charset=utf-8",
                               is_head ? NULL : nf, strlen(nf), conn_close_hdr);
        }
        return;
    }

    /* ---- 11. GET/HEAD /media/<rest> ---- */
    if (clean_len > 7u && memcmp(clean_path, "/media/", 7u) == 0) {
        const char *rest = clean_path + 7u;
        if (has_hex16_bust_prefix(rest)) {
            rest += 18u;
        }
        if (rest[0] != '\0' && srv->has_public_root) {
            static const char *const audio_exts[] = {
                "", ".mp3", ".m4a", ".aac", ".ogg", ".oga", ".opus", ".wav"
            };
            char rel[PATH_MAX];
            for (size_t ei = 0u; ei < sizeof(audio_exts) / sizeof(audio_exts[0]); ei++) {
                if (ei == 0u && strchr(rest, '.') == NULL) continue;
                int rn = snprintf(rel, sizeof(rel), "assets/audio/%s%s", rest, audio_exts[ei]);
                if (rn <= 0 || (size_t)rn >= sizeof(rel)) continue;
                bool not_found = false;
                if (serve_file_from_root(srv, idx, srv->public_root, srv->public_root_len,
                                         rel, is_head,
                                         saved_range_len ? saved_range : NULL, saved_range_len,
                                         conn_close_hdr, &not_found)) {
                    return;
                }
                if (!not_found) return; /* error response already sent */
            }
        }
        const char *nf = "Not Found\n";
        send_http_response(srv, idx, 404, "Not Found", "text/plain; charset=utf-8",
                           is_head ? NULL : nf, strlen(nf), conn_close_hdr);
        return;
    }

    /* ---- 12. GET/HEAD /data/<file> ---- */
    if (clean_len > 6u && memcmp(clean_path, "/data/", 6u) == 0) {
        const char *rel = clean_path + 6u;
        bool not_found = true;
        if (srv->has_data_root) {
            /* Enforce official version directory gating under data/versions/ */
            bool allowed = true;
            if (srv->versions && rel_path_is_safe(rel)) {
                char probe[PATH_MAX];
                int pn = snprintf(probe, sizeof(probe), "%s/%s", srv->data_root, rel);
                if (pn > 0 && (size_t)pn < sizeof(probe)) {
                    allowed = sh_versions_data_path_allowed(srv->versions, probe);
                }
            }
            if (allowed) {
                if (serve_file_from_root_ex(srv, idx, srv->data_root, srv->data_root_len,
                                            rel, is_head,
                                            saved_range_len ? saved_range : NULL, saved_range_len,
                                            conn_close_hdr, &not_found, has_v_query)) {
                    return;
                }
                if (!not_found) return;
            }
        }
        if (strcmp(rel, "local-assets.json") == 0 ||
            strcmp(rel, "local-fx.json") == 0 ||
            strcmp(rel, "local-fx-collab.json") == 0) {
            static const char fb_json[] = "{\"version\":1,\"source\":\"none\",\"count\":0,\"groups\":{}}";
            send_http_response_ex(srv, idx, 200, "OK", "application/json",
                                  "Cache-Control: no-store\r\n",
                                  is_head ? NULL : fb_json, sizeof(fb_json) - 1u, false, conn_close_hdr);
            return;
        }
        const char *nf = "Not Found\n";
        send_http_response(srv, idx, 404, "Not Found", "text/plain; charset=utf-8",
                           is_head ? NULL : nf, strlen(nf), conn_close_hdr);
        return;
    }

    /* ---- 13. GET/HEAD /shared/<path> ---- */
    if (clean_len > 8u && memcmp(clean_path, "/shared/", 8u) == 0) {
        if (srv->has_shared_root) {
            (void)serve_file_from_root(srv, idx, srv->shared_root, srv->shared_root_len,
                                       clean_path + 8u, is_head,
                                       saved_range_len ? saved_range : NULL, saved_range_len,
                                       conn_close_hdr, NULL);
        } else {
            const char *nf = "Not Found\n";
            send_http_response(srv, idx, 404, "Not Found", "text/plain; charset=utf-8",
                               is_head ? NULL : nf, strlen(nf), conn_close_hdr);
        }
        return;
    }

    /* ---- 14. GET/HEAD /sim/<path> (.js ONLY, strictly deny nodedata.js) ---- */
    if (clean_len > 5u && memcmp(clean_path, "/sim/", 5u) == 0) {
        const char *rel = clean_path + 5u;
        size_t rlen = strlen(rel);
        const char *slash = strrchr(rel, '/');
        const char *base = slash ? (slash + 1) : rel;
        bool is_js = (rlen > 3u && strcasecmp(rel + rlen - 3u, ".js") == 0);
        bool is_nodedata = (strcasecmp(base, "nodedata.js") == 0);
        if (is_js && !is_nodedata && srv->has_sim_root) {
            (void)serve_file_from_root(srv, idx, srv->sim_root, srv->sim_root_len,
                                       rel, is_head,
                                       saved_range_len ? saved_range : NULL, saved_range_len,
                                       conn_close_hdr, NULL);
        } else {
            const char *nf = "Not Found\n";
            send_http_response(srv, idx, 404, "Not Found", "text/plain; charset=utf-8",
                               is_head ? NULL : nf, strlen(nf), conn_close_hdr);
        }
        return;
    }

    /* ---- 14b. GET/HEAD /api/identity -> 405 Method Not Allowed ---- */
    if (clean_len == 13u && memcmp(clean_path, "/api/identity", 13u) == 0) {
        send_http_response(srv, idx, 405, "Method Not Allowed", "text/plain",
                           is_head ? NULL : "Method Not Allowed", 18u, conn_close_hdr);
        return;
    }

    /* ---- 15. GET/HEAD / or /<path> from public_dir (with /assets/~hex/ & /fonts/~hex/ strip) ---- */
    if (!srv->has_public_root) {
        const char *nf = "Not Found\n";
        send_http_response(srv, idx, 404, "Not Found", "text/plain; charset=utf-8",
                           is_head ? NULL : nf, strlen(nf), conn_close_hdr);
        return;
    }

    char pub_rel[PATH_MAX];
    bool pub_imm = false;
    char page_cookie_hdr[SH_IDENTITY_MAX_LEN + 128u];
    page_cookie_hdr[0] = '\0';
    if ((clean_len == 1u && clean_path[0] == '/') ||
        (clean_len == 11u && memcmp(clean_path, "/index.html", 11u) == 0)) {
        if (srv->id_ring.count > 0u) {
            int64_t now_ms = srv_now_ms();
            ShIdentity prev_id, issued;
            bool has_prev = (saved_cookie[0] != '\0' &&
                             sh_identity_verify(&srv->id_ring, saved_cookie, strlen(saved_cookie), now_ms, &prev_id));
            int64_t issue_ms = (has_prev && now_ms <= prev_id.iat) ? (prev_id.iat + 1) : now_ms;
            if (sh_identity_issue(&srv->id_ring, has_prev ? &prev_id : NULL, issue_ms, NULL, &issued)) {
                srv->id_issued_cnt++;
                snprintf(page_cookie_hdr, sizeof(page_cookie_hdr),
                         "Set-Cookie: sp_id=%s; Path=/; Max-Age=34560000; HttpOnly; SameSite=Lax\r\n",
                         issued.token);
            }
        }
        if (srv->cfg.client_build_mode) {
            char bprobe[PATH_MAX];
            struct stat bst;
            if (snprintf(bprobe, sizeof(bprobe), "%s/build/index.html", srv->public_root) > 0 &&
                stat(bprobe, &bst) == 0 && S_ISREG(bst.st_mode)) {
                snprintf(pub_rel, sizeof(pub_rel), "build/index.html");
            } else {
                snprintf(pub_rel, sizeof(pub_rel), "index.html");
            }
        } else {
            snprintf(pub_rel, sizeof(pub_rel), "index.html");
        }
    } else if (clean_len > 26u && memcmp(clean_path, "/assets/", 8u) == 0 &&
               has_hex16_bust_prefix(clean_path + 8u)) {
        snprintf(pub_rel, sizeof(pub_rel), "assets/%s", clean_path + 26u);
    } else if (clean_len > 25u && memcmp(clean_path, "/fonts/", 7u) == 0 &&
               has_hex16_bust_prefix(clean_path + 7u)) {
        snprintf(pub_rel, sizeof(pub_rel), "fonts/%s", clean_path + 25u);
    } else {
        snprintf(pub_rel, sizeof(pub_rel), "%s", clean_path + 1u);
        if (clean_len > 14u && memcmp(clean_path, "/build/assets/", 14u) == 0) {
            pub_imm = true;
        }
    }

    (void)serve_file_from_root_hdr(srv, idx, srv->public_root, srv->public_root_len,
                                   pub_rel, is_head,
                                   saved_range_len ? saved_range : NULL, saved_range_len,
                                   conn_close_hdr, NULL, pub_imm,
                                   page_cookie_hdr[0] ? page_cookie_hdr : NULL);
}

/* =========================================================================
 * Part 8: Non-Blocking Accept, RX Loop & 1 Hz Periodic Timers
 * ========================================================================= */

static bool rx_buf_ensure(ShServer *srv, ShConn *c, size_t min_free) {
    if (c->rx_cap - c->rx_len >= min_free) return true;
    size_t max_rx = srv->cfg.ws_max_payload + 32u;
    if (c->state == SH_CONN_CLUSTER || c->state == SH_CONN_COORD_LINK || c->state == SH_CONN_GAME_LINK) {
        if (SH_LINK_MAX_FRAME + 64u > max_rx) max_rx = SH_LINK_MAX_FRAME + 64u;
    }
    if (c->state == SH_CONN_HTTP && c->http_max_rx > max_rx) {
        max_rx = c->http_max_rx;
    }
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
            } else if (conn_is_ws_like(c->state)) {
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
        c->link_parent_idx = -1;
        c->game_conn_idx = -1;
        c->addr_hash = srv_hash_u32(peer.sin_addr.s_addr);
        if (!inet_ntop(AF_INET, &peer.sin_addr, c->remote_ip, sizeof(c->remote_ip))) {
            snprintf(c->remote_ip, sizeof(c->remote_ip), "127.0.0.1");
        }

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

    /* 0. OnlineLimit hot-reload check, process load sampling & cluster telemetry */
    srv_perf_sample(srv, now_ms, false);
    if (srv->cfg.role == SH_ROLE_GAME_NODE) {
        srv_gamenode_push_telemetry(srv, now_ms);
    } else if (srv->cfg.role == SH_ROLE_COORDINATOR) {
        for (uint32_t gi = 0u; gi < srv->game_node_count; gi++) {
            ShClusterNode *gn = &srv->game_nodes[gi];
            if (gn->has_telemetry && gn->healthy &&
                (now_ms - gn->telemetry_at_ms) > SH_SRV_TELEMETRY_STALE_MS) {
                gn->healthy = false;
            }
        }
    }
    if (srv->has_online_limit) {
        srv_sync_maintenance(srv, now_ms, false);
    }
    if (srv->cfg.role == SH_ROLE_INGRESS) {
        srv_ingress_ensure_coord_link(srv, now_ms);
    }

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
        if (expired[i].room_disposed && expired[i].room_idx >= 0) {
            room_match_dispose(srv, expired[i].room_idx);
        } else if (!expired[i].room_disposed && expired[i].room_idx >= 0) {
            broadcast_room_state(srv, expired[i].room_idx, now_ms);
        }
    }
    (void)sh_mm_sweep(srv->mm, now_ms);

    /* Sweep expired official version switch votes */
    {
        int32_t vexp[32];
        uint32_t nvexp = sh_lobby_sweep_version_votes(srv->lobby, now_ms, vexp, 32u);
        for (uint32_t i = 0; i < nvexp; i++) {
            broadcast_room_state(srv, vexp[i], now_ms);
            static const char exp_n[] =
                "{\"t\":\"m.toast\",\"text\":\"\xe5\x88\x87\xe6\x8d\xa2\xe7\x89\x88\xe6\x9c\xac\xe6\x8a\x95\xe7\xa5\xa8\xe5\xb7\xb2\xe8\xb6\x85\xe6\x97\xb6\xef\xbc\x8c\xe5\x90\x8c\xe7\x9b\x9f\xe7\x89\x88\xe6\x9c\xac\xe6\x9c\xaa\xe6\x94\xb9\xe5\x8f\x98\",\"kind\":\"warn\"}";
            broadcast_room_text(srv, vexp[i], exp_n, sizeof(exp_n) - 1u);
        }
    }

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

static void srv_on_match_tick(ShServer *srv) {
    uint64_t expirations = 0;
    while (read(srv->match_timer_fd, &expirations, sizeof(expirations)) > 0) {}

    if (srv->active_matches == 0u || !srv->room_matches) return;

    int64_t now_ms = srv_now_ms();
    for (uint32_t ridx = 0u; ridx < srv->room_match_cap; ridx++) {
        ShRoomMatch *rm = &srv->room_matches[ridx];
        if (!rm->lm) continue;
        if (rm->prepared && !rm->cluster_bound) continue;

        ShMatchEmitCtx ectx = { .srv = srv, .rm = rm };
        sh_live_match_tick(rm->lm, now_ms, match_emit_cb, &ectx);
        srv_persist_match_checkpoint(srv, rm);

        /* Reconcile AI takeover votes if phase left PREP or vote expired */
        ShRoom *rr = (ShRoom *)sh_lobby_get_room(srv->lobby, (int32_t)ridx);
        if (rr && rr->ai_takeover) {
            bool dropped = false;
            for (uint32_t vi = 0u; vi < SH_AI_TAKEOVER_MAX_VOTES; vi++) {
                ShAiTakeoverVote *v = &rr->ai_takeover_votes[vi];
                if (!v->active) continue;
                if (rm->lm->phase != SH_PHASE_PREP || rm->lm->round != v->round || now_ms >= v->expires_ms) {
                    v->active = 0u;
                    dropped = true;
                }
            }
            if (dropped) {
                rr->dirty_gen++;
                broadcast_room_state(srv, (int32_t)ridx, now_ms);
            }
        }

        if (rm->lm && (rm->lm->phase == SH_PHASE_ENDED ||
                       (rm->lm->phase == SH_PHASE_RESULT && rm->lm->result_emitted))) {
            room_match_finish(srv, (int32_t)ridx, now_ms);
        }
    }
}

/* =========================================================================
 * Part 9: Public ShServer API
 * ========================================================================= */

static bool resolve_dir_root(const char *path, char out[PATH_MAX], size_t *out_len) {
    if (!path || !path[0]) return false;
    if (!realpath(path, out)) return false;
    struct stat st;
    if (stat(out, &st) != 0 || !S_ISDIR(st.st_mode)) return false;
    size_t n = strlen(out);
    while (n > 1u && out[n - 1u] == '/') {
        out[--n] = '\0';
    }
    *out_len = n;
    return true;
}

static bool resolve_repo_subdir(
    const char *repo_root, const char *sub, char out[PATH_MAX], size_t *out_len)
{
    char joined[PATH_MAX];
    int n = snprintf(joined, sizeof(joined), "%s/%s", repo_root, sub);
    if (n <= 0 || (size_t)n >= sizeof(joined)) return false;
    return resolve_dir_root(joined, out, out_len);
}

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
    cfg->match_tick_ms = SH_SERVER_MATCH_TICK_MS;
    cfg->reuse_port = true;
    cfg->ws_compression = true;
    cfg->role = SH_ROLE_STANDALONE;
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
        if (srv->cfg.match_tick_ms == 0u)     srv->cfg.match_tick_ms = SH_SERVER_MATCH_TICK_MS;
    }

    srv->listen_fd = -1;
    srv->epoll_fd = -1;
    srv->timer_fd = -1;
    srv->match_timer_fd = -1;
    srv->wakeup_fd = -1;
    srv->coord_link_idx = -1;
    srv->started_mono_ms = srv_mono_ms();
    srv->perf.window_start_mono_ms = srv->started_mono_ms;
    srv->perf.prev_cpu_us = srv_cpu_us();
    snprintf(srv->perf.load_state, sizeof(srv->perf.load_state), "normal");
    atomic_init(&srv->stop_flag, false);
    atomic_init(&srv->force_limit_poll, false);
    atomic_init(&srv->limit_poll_gen, 0u);

    const char *nid = (srv->cfg.node_id && srv->cfg.node_id[0] != '\0') ? srv->cfg.node_id : "node-1";
    snprintf(srv->node_id, sizeof(srv->node_id), "%s", nid);

    if (!srv_init_keyring_ex(&srv->id_ring, srv->cfg.identity_key_file, srv->cfg.identity_secret, "k1", &srv->id_keys_from_file) ||
        !srv_init_keyring_ex(&srv->rc_ring, srv->cfg.result_key_file, srv->cfg.result_secret, "r1", &srv->rc_keys_from_file)) {
        sh_server_destroy(srv);
        return NULL;
    }
    if (srv->cfg.owner_file && srv->cfg.owner_file[0] != '\0') {
        srv_load_owner_file(srv, srv->cfg.owner_file);
    }

    char secret_file_buf[512];
    secret_file_buf[0] = '\0';
    const char *csec = srv->cfg.cluster_secret;
    if ((!csec || !csec[0]) && srv->cfg.cluster_secret_file && srv->cfg.cluster_secret_file[0]) {
        FILE *sf = fopen(srv->cfg.cluster_secret_file, "rb");
        if (sf) {
            size_t nr = fread(secret_file_buf, 1u, sizeof(secret_file_buf) - 1u, sf);
            fclose(sf);
            secret_file_buf[nr] = '\0';
            while (nr > 0u && (secret_file_buf[nr - 1u] == '\n' || secret_file_buf[nr - 1u] == '\r' ||
                               secret_file_buf[nr - 1u] == ' ' || secret_file_buf[nr - 1u] == '\t')) {
                secret_file_buf[--nr] = '\0';
            }
            if (nr > 0u) csec = secret_file_buf;
        }
    }

    if (csec && csec[0] != '\0') {
        size_t slen = strlen(csec);
        uint8_t derived[SH_SHA256_DIGEST_SIZE];
        const uint8_t *ckey = (const uint8_t *)csec;
        size_t ckey_len = slen;
        if (slen < SH_SHA256_DIGEST_SIZE || slen > SH_SHA256_BLOCK_SIZE) {
            sh_sha256((const uint8_t *)csec, slen, derived);
            ckey = derived;
            ckey_len = sizeof(derived);
        }
        memcpy(srv->cluster_key, ckey, ckey_len);
        srv->cluster_key_len = ckey_len;
        if (!sh_ticket_authority_init(&srv->ticket_auth, ckey, ckey_len, NULL,
                                      SH_TICKET_DEFAULT_TTL_MS, SH_TICKET_MAX_FUTURE_SKEW_MS) ||
            !sh_rpc_auth_init(&srv->rpc_auth, ckey, ckey_len, srv->node_id,
                              SH_RPC_DEFAULT_MAX_AGE_MS, SH_RPC_DEFAULT_MAX_FUTURE_MS,
                              SH_NONCE_DEFAULT_CAPACITY) ||
            !sh_link_auth_init(&srv->link_auth, ckey, ckey_len, srv->node_id,
                               SH_RPC_DEFAULT_MAX_AGE_MS, SH_RPC_DEFAULT_MAX_FUTURE_MS,
                               SH_NONCE_DEFAULT_CAPACITY) ||
            !sh_link_auth_init(&srv->coord_link_auth, ckey, ckey_len, "coordinator",
                               SH_RPC_DEFAULT_MAX_AGE_MS, SH_RPC_DEFAULT_MAX_FUTURE_MS,
                               SH_NONCE_DEFAULT_CAPACITY) ||
            !sh_rpc_auth_init(&srv->coord_rpc_auth, ckey, ckey_len, "coordinator",
                              SH_RPC_DEFAULT_MAX_AGE_MS, SH_RPC_DEFAULT_MAX_FUTURE_MS,
                              SH_NONCE_DEFAULT_CAPACITY)) {
            sh_server_destroy(srv);
            return NULL;
        }
        srv->has_cluster_auth = true;
    }

    /* Parse coordinator host:port (for ingress & game-node roles) */
    if (srv->cfg.coordinator_host && srv->cfg.coordinator_host[0]) {
        const char *ch = srv->cfg.coordinator_host;
        const char *colon = strchr(ch, ':');
        if (colon && colon > ch) {
            size_t hl = (size_t)(colon - ch);
            if (hl >= sizeof(srv->coord_host)) hl = sizeof(srv->coord_host) - 1u;
            memcpy(srv->coord_host, ch, hl);
            srv->coord_host[hl] = '\0';
            unsigned long p = strtoul(colon + 1, NULL, 10);
            srv->coord_port = (p > 0ul && p <= 65535ul) ? (uint16_t)p : 3000u;
        } else {
            snprintf(srv->coord_host, sizeof(srv->coord_host), "%s", ch);
            srv->coord_port = srv->cfg.coordinator_port ? srv->cfg.coordinator_port : 3000u;
        }
    }

    /* Parse game_nodes CSV: id1=host1:port1,id2=host2:port2,... (for coordinator role) */
    if (srv->cfg.game_nodes_csv && srv->cfg.game_nodes_csv[0] && srv->has_cluster_auth) {
        const char *p = srv->cfg.game_nodes_csv;
        while (*p && srv->game_node_count < SH_CPROXY_MAX_NODES) {
            while (*p == ',' || *p == ' ' || *p == '\t') p++;
            if (!*p) break;
            const char *comma = strchr(p, ',');
            size_t tlen = comma ? (size_t)(comma - p) : strlen(p);
            if (tlen > 0u && tlen < 256u) {
                char entry[256];
                memcpy(entry, p, tlen);
                entry[tlen] = '\0';
                char *eq = strchr(entry, '=');
                char *hp = eq ? (eq + 1) : entry;
                if (eq) *eq = '\0';
                char *col = strrchr(hp, ':');
                if (col && col > hp) {
                    *col = '\0';
                    unsigned long port = strtoul(col + 1, NULL, 10);
                    if (port > 0ul && port <= 65535ul) {
                        ShClusterNode *gn = &srv->game_nodes[srv->game_node_count];
                        memset(gn, 0, sizeof(*gn));
                        gn->kind = SH_CNODE_GAME_NODE;
                        snprintf(gn->node_id, sizeof(gn->node_id), "%.127s", eq ? entry : hp);
                        snprintf(gn->host, sizeof(gn->host), "%.127s", hp);
                        gn->port = (uint16_t)port;
                        gn->healthy = true;
                        if (sh_rpc_auth_init(&gn->rpc_auth, srv->cluster_key, srv->cluster_key_len,
                                             gn->node_id, SH_RPC_DEFAULT_MAX_AGE_MS,
                                             SH_RPC_DEFAULT_MAX_FUTURE_MS, SH_NONCE_DEFAULT_CAPACITY)) {
                            srv->game_node_count++;
                        }
                    }
                }
            }
            p = comma ? (comma + 1) : (p + tlen);
        }
    }

    if (srv->cfg.limit_file && srv->cfg.limit_file[0] != '\0') {
        if (!sh_online_limit_init(&srv->online_limit, srv->cfg.limit_file,
                                  SH_ONLINE_LIMIT_DEFAULT_POLL_MS, NULL, NULL)) {
            sh_server_destroy(srv);
            return NULL;
        }
        srv->has_online_limit = true;
        (void)sh_online_limit_poll(&srv->online_limit, srv_now_ms(), true);
        srv->last_maintenance = srv->online_limit.values.maintenance;
    }

    if ((srv->cfg.redis_url && srv->cfg.redis_url[0] != '\0') ||
        (srv->cfg.disk_persist_dir && srv->cfg.disk_persist_dir[0] != '\0')) {
        char redis_url_auth[512];
        const char *eff_redis = srv->cfg.redis_url;
        if (eff_redis && eff_redis[0] &&
            srv->cfg.redis_password_file && srv->cfg.redis_password_file[0] &&
            strncmp(eff_redis, "redis://", 8u) == 0 && strchr(eff_redis + 8u, '@') == NULL) {
            FILE *pf = fopen(srv->cfg.redis_password_file, "rb");
            if (pf) {
                char pass[256];
                size_t nr = fread(pass, 1u, sizeof(pass) - 1u, pf);
                fclose(pf);
                pass[nr] = '\0';
                while (nr > 0u && (pass[nr - 1u] == '\n' || pass[nr - 1u] == '\r')) pass[--nr] = '\0';
                if (nr > 0u &&
                    snprintf(redis_url_auth, sizeof(redis_url_auth), "redis://:%s@%s", pass, eff_redis + 8u) > 0) {
                    eff_redis = redis_url_auth;
                }
            }
        }
        ShPersisterConfig pcfg;
        sh_persister_config_default(&pcfg);
        pcfg.redis_url = eff_redis;
        pcfg.disk_dir = srv->cfg.disk_persist_dir;
        pcfg.fallback_to_disk = true;
        srv->persister = sh_persister_create(&pcfg);
        if (!srv->persister) {
            sh_server_destroy(srv);
            return NULL;
        }
    }

    srv->data_dir_explicit = (srv->cfg.data_dir != NULL && srv->cfg.data_dir[0] != '\0');

    if (srv->cfg.repo_dir && srv->cfg.repo_dir[0]) {
        srv->has_repo_root = resolve_dir_root(srv->cfg.repo_dir, srv->repo_root, &srv->repo_root_len);
    }

    if (srv->cfg.public_dir && srv->cfg.public_dir[0]) {
        srv->has_public_root = resolve_dir_root(srv->cfg.public_dir, srv->public_root, &srv->public_root_len);
    } else if (srv->has_repo_root) {
        srv->has_public_root = resolve_repo_subdir(srv->repo_root, "public", srv->public_root, &srv->public_root_len);
    }

    if (srv->cfg.data_dir && srv->cfg.data_dir[0]) {
        srv->has_data_root = resolve_dir_root(srv->cfg.data_dir, srv->data_root, &srv->data_root_len);
    } else if (srv->has_repo_root) {
        srv->has_data_root = resolve_repo_subdir(srv->repo_root, "data", srv->data_root, &srv->data_root_len);
    }

    if (srv->cfg.shared_dir && srv->cfg.shared_dir[0]) {
        srv->has_shared_root = resolve_dir_root(srv->cfg.shared_dir, srv->shared_root, &srv->shared_root_len);
    } else if (srv->has_repo_root) {
        srv->has_shared_root = resolve_repo_subdir(srv->repo_root, "shared", srv->shared_root, &srv->shared_root_len);
    }

    if (srv->cfg.sim_dir && srv->cfg.sim_dir[0]) {
        srv->has_sim_root = resolve_dir_root(srv->cfg.sim_dir, srv->sim_root, &srv->sim_root_len);
    } else if (srv->has_repo_root) {
        srv->has_sim_root = resolve_repo_subdir(srv->repo_root, "server/sim", srv->sim_root, &srv->sim_root_len);
    }

    if (srv->cfg.packs_dir && srv->cfg.packs_dir[0]) {
        srv->has_packs_root = resolve_dir_root(srv->cfg.packs_dir, srv->packs_root, &srv->packs_root_len);
    } else if (srv->has_repo_root) {
        srv->has_packs_root = resolve_repo_subdir(srv->repo_root, "packs", srv->packs_root, &srv->packs_root_len);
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

    if (!fd_map_ensure(srv, 1024) || !session_map_ensure(srv, 256) || !room_match_ensure(srv, 64)) {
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
    if (srv->has_online_limit) {
        ShLobbyCaps caps = srv->cfg.has_lobby_caps ? srv->cfg.lobby_caps : (ShLobbyCaps){0};
        if (srv->online_limit.values.limit > 0) caps.online_limit = (uint32_t)srv->online_limit.values.limit;
        caps.maintenance = srv->last_maintenance ? 1u : 0u;
        sh_lobby_set_caps(srv->lobby, &caps);
    }

    if (!srv_init_game_data(srv)) {
        sh_server_destroy(srv);
        return NULL;
    }

    srv->versions = sh_versions_create(
        srv->has_data_root ? srv->data_root : srv->cfg.data_dir,
        srv->has_shared_root ? srv->shared_root : srv->cfg.shared_dir,
        srv->has_sim_root ? srv->sim_root : srv->cfg.sim_dir,
        srv->cfg.versions_csv,
        srv->cfg.version_default,
        srv->ds);
    if (srv->versions) {
        sh_lobby_set_versions(srv->lobby, srv->versions,
                              srv->cfg.version_vote_ms, srv->cfg.version_retry_ms);
    }

    int32_t pool_threads = (srv->cfg.worker_threads > 0u) ? (int32_t)srv->cfg.worker_threads : 1;
    srv->battle_pool = sh_pool_create(pool_threads);
    if (!srv->battle_pool) {
        sh_server_destroy(srv);
        return NULL;
    }

    srv->epoll_fd = epoll_create1(EPOLL_CLOEXEC);
    srv->wakeup_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    srv->timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    srv->match_timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (srv->epoll_fd < 0 || srv->wakeup_fd < 0 || srv->timer_fd < 0 || srv->match_timer_fd < 0) {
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

    struct itimerspec mits;
    memset(&mits, 0, sizeof(mits));
    mits.it_interval.tv_sec = (time_t)(srv->cfg.match_tick_ms / 1000u);
    mits.it_interval.tv_nsec = (long)((srv->cfg.match_tick_ms % 1000u) * 1000000u);
    mits.it_value = mits.it_interval;
    if (timerfd_settime(srv->match_timer_fd, 0, &mits, NULL) != 0) {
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
    ev.data.fd = srv->match_timer_fd;
    if (epoll_ctl(srv->epoll_fd, EPOLL_CTL_ADD, srv->match_timer_fd, &ev) != 0) {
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
    if (srv->room_matches) {
        for (uint32_t i = 0; i < srv->room_match_cap; i++) {
            if (srv->room_matches[i].lm) {
                sh_live_match_destroy(srv->room_matches[i].lm);
                srv->room_matches[i].lm = NULL;
            }
        }
        free(srv->room_matches);
        srv->room_matches = NULL;
        srv->room_match_cap = 0u;
        srv->active_matches = 0u;
    }

    if (srv->listen_fd >= 0)      close(srv->listen_fd);
    if (srv->timer_fd >= 0)       close(srv->timer_fd);
    if (srv->match_timer_fd >= 0) close(srv->match_timer_fd);
    if (srv->wakeup_fd >= 0)      close(srv->wakeup_fd);
    if (srv->epoll_fd >= 0)       close(srv->epoll_fd);

    if (srv->battle_pool) {
        sh_pool_destroy(srv->battle_pool);
        srv->battle_pool = NULL;
    }
    for (uint32_t i = 0; i < SH_OFFICIAL_VERSION_COUNT; i++) {
        if (srv->ver_bundles[i]) {
            srv_version_bundle_destroy(srv->ver_bundles[i]);
            srv->ver_bundles[i] = NULL;
        }
        if (srv->settings_cats[i]) {
            sh_settings_catalog_destroy(srv->settings_cats[i]);
            srv->settings_cats[i] = NULL;
        }
    }
    if (srv->versions) {
        sh_versions_destroy(srv->versions);
        srv->versions = NULL;
    }
    srv_destroy_game_data(srv);

    slab_destroy(&srv->rx_slab);
    slab_destroy(&srv->tx_slab);

    if (srv->delta) sh_delta_destroy(srv->delta);
    if (srv->mm)    sh_mm_destroy(srv->mm);
    if (srv->lobby) sh_lobby_destroy(srv->lobby);

    if (srv->has_cluster_auth) {
        sh_rpc_auth_destroy(&srv->rpc_auth);
        sh_link_auth_destroy(&srv->link_auth);
        sh_link_auth_destroy(&srv->coord_link_auth);
        sh_rpc_auth_destroy(&srv->coord_rpc_auth);
        for (uint32_t gi = 0u; gi < srv->game_node_count; gi++) {
            sh_rpc_auth_destroy(&srv->game_nodes[gi].rpc_auth);
        }
        srv->game_node_count = 0u;
        srv->has_cluster_auth = false;
    }
    if (srv->persister) {
        sh_persister_destroy(srv->persister);
        srv->persister = NULL;
    }
    free(srv->cp_buf);
    srv->cp_buf = NULL;
    srv->cp_cap = 0u;

    for (int i = 0; i < 16; i++) {
        if (srv->deflate_ctxs[i]) {
            sh_ws_deflate_destroy(srv->deflate_ctxs[i]);
            srv->deflate_ctxs[i] = NULL;
        }
    }

    free(srv->conns);
    free(srv->conn_free);
    free(srv->fd_to_conn);
    free(srv->session_to_conn);
    free(srv->session_tokens);
    free(srv->session_kicked);
    free(srv->hb_heads);
    free(srv->bcast_buf);
    free(srv->bcast_comp_buf);
    free(srv->deflate_buf);
    free(srv->inflate_buf);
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

    int64_t step_t0 = (n > 0) ? srv_mono_ns() : 0;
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
        if (fd == srv->match_timer_fd) {
            srv_on_match_tick(srv);
            continue;
        }
        if (fd == srv->wakeup_fd) {
            uint64_t v = 0;
            while (read(srv->wakeup_fd, &v, sizeof(v)) > 0) {}
            if (atomic_exchange_explicit(&srv->force_limit_poll, false, memory_order_acq_rel)) {
                if (srv->has_online_limit) {
                    (void)sh_online_limit_poll(&srv->online_limit, srv_now_ms(), true);
                }
                atomic_fetch_add_explicit(&srv->limit_poll_gen, 1u, memory_order_release);
            }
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
    if (n > 0) {
        srv_perf_record_step(srv, srv_mono_ns() - step_t0);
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
    out_stats->active_matches = srv->active_matches;
    out_stats->data_loaded = (srv->ds != NULL);
    out_stats->stages = srv->ds
                            ? (uint32_t)srv->ds->stage_count
                            : (srv->owned_default_grid ? 1u : 0u);
    out_stats->chess = srv->ds
                           ? (uint32_t)srv->ds->chess_count
                           : (uint32_t)srv->catalog.num_chess;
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

SH_API void sh_server_poll_online_limit(ShServer *srv) {
    if (!srv || !srv->has_online_limit) return;
    uint64_t gen = atomic_load_explicit(&srv->limit_poll_gen, memory_order_acquire);
    atomic_store_explicit(&srv->force_limit_poll, true, memory_order_release);
    if (srv->wakeup_fd >= 0) {
        uint64_t one = 1u;
        ssize_t r = write(srv->wakeup_fd, &one, sizeof(one));
        (void)r;
    }
    int64_t deadline = srv_mono_ms() + 500;
    while (atomic_load_explicit(&srv->limit_poll_gen, memory_order_acquire) == gen &&
           srv_mono_ms() < deadline) {
        struct timespec ts = { 0, 1000000L }; /* 1 ms */
        nanosleep(&ts, NULL);
    }
}

static bool ws_json_should_compress(const char *utf8, size_t len) {
    if (!utf8 || len < 10u) return false;
    const uint8_t *v = NULL;
    size_t vl = 0u;
    if (!js_find_field((const uint8_t *)utf8, len, "t", &v, &vl)) return false;
    if (vl < 2u || v[0] != '"' || v[vl - 1u] != '"') return false;
    return sh_net_is_compressible_type(v + 1u, vl - 2u);
}

SH_API bool sh_server_send_text(
    ShServer *srv, uint32_t conn_id, const char *utf8, size_t len, bool droppable_snap)
{
    if (!srv || conn_id == 0u || conn_id > srv->max_conns || (!utf8 && len > 0u)) return false;
    int32_t idx = (int32_t)(conn_id - 1u);
    ShConn *c = &srv->conns[idx];
    if (c->active && c->state == SH_CONN_WS && !c->is_virtual && c->deflate_enabled &&
        len > 0u && ws_json_should_compress(utf8, len)) {
        ShWsDeflateCtx *dctx = srv_get_deflate_ctx(srv, c->deflate_srv_wb);
        size_t need_comp = len + 128u;
        if (dctx && srv_ensure_u8_buf(&srv->deflate_buf, &srv->deflate_cap, need_comp)) {
            size_t comp_len = 0u;
            if (sh_ws_deflate_compress(dctx, (const uint8_t *)utf8, len,
                                       srv->deflate_buf, srv->deflate_cap, &comp_len) == SH_DEFLATE_OK) {
                return conn_send_ws_frame_ex(srv, idx, SH_WS_OP_TEXT, true,
                                             srv->deflate_buf, comp_len, droppable_snap);
            }
        }
    }
    return conn_send_ws_frame_ex(srv, idx, SH_WS_OP_TEXT, false,
                                 (const uint8_t *)utf8, len, droppable_snap);
}

SH_API uint32_t sh_server_broadcast_text(
    ShServer *srv, const uint32_t *conn_ids, uint32_t count,
    const char *utf8, size_t len, bool droppable_snap)
{
    if (!srv || !conn_ids || count == 0u || (!utf8 && len > 0u)) return 0u;

    bool compressible = (len > 0u) && ws_json_should_compress(utf8, len);
    bool need_plain = false;
    uint32_t wb_mask = 0u;
    uint32_t sent = 0u;

    for (uint32_t i = 0; i < count; i++) {
        uint32_t cid = conn_ids[i];
        if (cid == 0u || cid > srv->max_conns) continue;
        const ShConn *c = &srv->conns[cid - 1u];
        if (!c->active || (c->state != SH_CONN_WS && c->state != SH_CONN_CLUSTER)) continue;
        if (c->is_virtual) {
            if (conn_send_ws_frame(srv, (int32_t)(cid - 1u), SH_WS_OP_TEXT,
                                   (const uint8_t *)utf8, len, droppable_snap)) {
                sent++;
            }
            continue;
        }
        if (compressible && c->state == SH_CONN_WS && c->deflate_enabled) {
            uint8_t wb = c->deflate_srv_wb;
            if (wb < SH_DEFLATE_MIN_WINDOW_BITS || wb > SH_DEFLATE_MAX_WINDOW_BITS) {
                wb = SH_DEFLATE_MAX_WINDOW_BITS;
            }
            wb_mask |= (UINT32_C(1) << wb);
        } else {
            need_plain = true;
        }
    }

    size_t plain_frame_len = 0u;

    /* Encode plain RFC 6455 TEXT frame ONCE if any plain recipient exists */
    if (need_plain) {
        size_t need = len + SH_WS_MAX_HEADER_LEN;
        if (!srv_ensure_u8_buf(&srv->bcast_buf, &srv->bcast_cap, need)) return sent;
        plain_frame_len = sh_ws_frame_encode(
            srv->bcast_buf, srv->bcast_cap, SH_WS_OP_TEXT, true, false,
            (const uint8_t *)utf8, len);
        if (plain_frame_len > 0u) {
            for (uint32_t i = 0; i < count; i++) {
                uint32_t cid = conn_ids[i];
                if (cid == 0u || cid > srv->max_conns) continue;
                int32_t idx = (int32_t)(cid - 1u);
                const ShConn *c = &srv->conns[idx];
                if (!c->active || c->is_virtual) continue;
                if (compressible && c->state == SH_CONN_WS && c->deflate_enabled) continue;
                if (conn_send_preencoded_ws(srv, idx, srv->bcast_buf, plain_frame_len, droppable_snap)) {
                    sent++;
                }
            }
        }
    }

    /* Encode compressed RFC 7692 TEXT frame ONCE per active server_max_window_bits */
    if (compressible && wb_mask != 0u) {
        for (uint8_t wb = SH_DEFLATE_MIN_WINDOW_BITS; wb <= SH_DEFLATE_MAX_WINDOW_BITS; wb++) {
            if ((wb_mask & (UINT32_C(1) << wb)) == 0u) continue;
            ShWsDeflateCtx *dctx = srv_get_deflate_ctx(srv, wb);
            size_t comp_len = 0u;
            size_t comp_frame_len = 0u;
            if (dctx && srv_ensure_u8_buf(&srv->deflate_buf, &srv->deflate_cap, len + 128u) &&
                sh_ws_deflate_compress(dctx, (const uint8_t *)utf8, len,
                                       srv->deflate_buf, srv->deflate_cap, &comp_len) == SH_DEFLATE_OK &&
                srv_ensure_u8_buf(&srv->bcast_comp_buf, &srv->bcast_comp_cap, comp_len + SH_WS_MAX_HEADER_LEN)) {
                comp_frame_len = sh_ws_frame_encode(
                    srv->bcast_comp_buf, srv->bcast_comp_cap, SH_WS_OP_TEXT, true, true,
                    srv->deflate_buf, comp_len);
            }
            for (uint32_t i = 0; i < count; i++) {
                uint32_t cid = conn_ids[i];
                if (cid == 0u || cid > srv->max_conns) continue;
                int32_t idx = (int32_t)(cid - 1u);
                const ShConn *c = &srv->conns[idx];
                if (!c->active || c->is_virtual || c->state != SH_CONN_WS || !c->deflate_enabled) continue;
                uint8_t cwb = c->deflate_srv_wb;
                if (cwb < SH_DEFLATE_MIN_WINDOW_BITS || cwb > SH_DEFLATE_MAX_WINDOW_BITS) {
                    cwb = SH_DEFLATE_MAX_WINDOW_BITS;
                }
                if (cwb != wb) continue;
                if (comp_frame_len > 0u) {
                    if (conn_send_preencoded_ws(srv, idx, srv->bcast_comp_buf, comp_frame_len, droppable_snap)) {
                        sent++;
                    }
                } else {
                    if (conn_send_ws_frame_ex(srv, idx, SH_WS_OP_TEXT, false,
                                              (const uint8_t *)utf8, len, droppable_snap)) {
                        sent++;
                    }
                }
            }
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
