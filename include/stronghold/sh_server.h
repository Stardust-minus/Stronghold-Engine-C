#ifndef STRONGHOLD_SH_SERVER_H
#define STRONGHOLD_SH_SERVER_H

/* =========================================================================
 * sh_server.h — Pure C23 Zero-Dependency Linux epoll WebSocket, HTTP Static
 *               File, Coop Lobby, Matchmaker & Cluster Ingress Server
 *
 * Wires directly into sh_net (AVX2 RFC 6455 codec, strict UTF-8 validator,
 * wsLanes, ShStateDelta, cluster link codec, dual-bucket rate limiter) and
 * sh_lobby (O(1) coop lobby, matchmaker, presence slicing, grace sweeper).
 * ========================================================================= */

#include "stronghold/sh_lobby.h"
#include "stronghold/sh_net.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Constants & Defaults
 * ========================================================================= */

#define SH_SERVER_DEFAULT_PORT         3000u
#define SH_SERVER_DEFAULT_MAX_CONNS    16384u
#define SH_SERVER_WS_MAX_PAYLOAD       (64u * 1024u)
#define SH_SERVER_SNAP_DROP_BYTES      (1u * 1024u * 1024u)
#define SH_SERVER_HARD_BUFFER_BYTES    (16u * 1024u * 1024u)
#define SH_SERVER_HEARTBEAT_SLICES     30u
#define SH_SERVER_HEARTBEAT_TICK_MS    1000u
#define SH_SERVER_MATCH_TICK_MS        33u
#define SH_SERVER_HTTP_MAX_HEADER      8192u
#define SH_SERVER_SUBPROTO_MAX         128u

/* =========================================================================
 * Embedded Pure-C RFC 3174 SHA-1, RFC 4648 Base64 & RFC 6455 Handshake
 * ========================================================================= */

/* Computes 20-byte SHA-1 digest (RFC 3174). Zero external dependencies. */
SH_API void sh_sha1(const uint8_t *data, size_t len, uint8_t out_digest[20]);

/* Encodes bytes into standard Base64 with '=' padding and NUL terminator.
 * Returns encoded length (excluding NUL), or 0 if out_cap is insufficient. */
SH_API size_t sh_base64_encode(const uint8_t *in, size_t in_len, char *out, size_t out_cap);

/* Computes RFC 6455 Sec-WebSocket-Accept = Base64(SHA1(key + GUID)).
 * Writes exact 28-char string + NUL into out_accept[29]. Returns true on success. */
SH_API bool sh_ws_compute_accept(const char *client_key, size_t key_len, char out_accept[29]);

/* =========================================================================
 * Server Configuration & Telemetry
 * ========================================================================= */

typedef struct ShServer ShServer;

typedef void (*ShServerClusterFrameFn)(
    ShServer *srv,
    uint32_t conn_id,
    const ShLinkDecoded *dec,
    const ShLinkFanoutTarget *targets,
    void *user_data);

typedef enum ShServerRole {
    SH_ROLE_STANDALONE  = 0,
    SH_ROLE_INGRESS     = 1,
    SH_ROLE_COORDINATOR = 2,
    SH_ROLE_GAME_NODE   = 3
} ShServerRole;

typedef struct ShServerConfig {
    const char            *bind_host;          /* NULL / "" / "any" -> INADDR_ANY; "localhost" -> loopback */
    uint16_t               port;               /* 0 -> OS ephemeral port */
    const char            *repo_dir;           /* Optional repo root (auto-populates public/data/shared/sim dirs) */
    const char            *public_dir;         /* Optional static asset directory (NULL disables static files) */
    const char            *data_dir;           /* Optional game data directory (NULL uses built-in synthetic data) */
    const char            *shared_dir;         /* Optional /shared/ JS directory */
    const char            *sim_dir;            /* Optional /sim/ JS directory */
    const char            *packs_dir;          /* Optional language packs directory (default: <repo>/packs) */
    uint32_t               max_conns;          /* 0 -> SH_SERVER_DEFAULT_MAX_CONNS (16384) */
    uint32_t               worker_threads;     /* Optional worker thread hint */
    size_t                 ws_max_payload;     /* 0 -> 64 KiB */
    size_t                 snap_drop_bytes;    /* 0 -> 1 MiB (b.snap drop threshold) */
    size_t                 hard_buffer_bytes;  /* 0 -> 16 MiB (hard disconnect threshold) */
    uint32_t               heartbeat_slices;   /* 0 -> 30 slices */
    uint32_t               heartbeat_tick_ms;  /* 0 -> 1000 ms per slice (30s full cycle) */
    uint32_t               match_tick_ms;      /* 0 -> 33 ms (~30 Hz live match reactor tick) */
    bool                   reuse_port;         /* Enable SO_REUSEPORT */
    bool                   bind_loopback;      /* Force INADDR_LOOPBACK when bind_host is NULL */
    bool                   disable_rate_limit; /* Disable per-connection token bucket (for benchmarks) */
    bool                   ws_compression;     /* Enable RFC 7692 permessage-deflate (default: true) */
    ShServerRole           role;               /* Server role (standalone|ingress|coordinator|game-node) */
    bool                   has_rate_limit_cfg;
    ShRateLimitConfig      rate_limit_cfg;
    bool                   has_lobby_caps;
    ShLobbyCaps            lobby_caps;
    bool                   has_mm_cfg;
    ShMmConfig             mm_cfg;
    ShServerClusterFrameFn on_cluster_frame;   /* Optional hook for /_cluster/link frames */
    void                  *user_data;

    /* Production cluster auth, ops, persistence & identity fields (all default NULL/0/false) */
    const char            *cluster_secret;     /* Shared cluster HMAC secret (--cluster-secret / ARK_CLUSTER_SECRET) */
    const char            *cluster_secret_file;/* Shared cluster HMAC secret file (--cluster-secret-file / ARK_CLUSTER_SECRET_FILE) */
    const char            *coordinator_host;   /* Coordinator host for ingress/game-node (--coordinator / ARK_COORDINATOR_HOST) */
    uint16_t               coordinator_port;   /* Coordinator port (default 3000; --coordinator-port / ARK_COORDINATOR_PORT) */
    const char            *game_nodes_csv;     /* Comma-separated id=host:port game nodes (--game-nodes / ARK_GAME_NODES) */
    const char            *identity_secret;    /* Identity keyring/secret (--identity-key / ARK_IDENTITY_SECRET) */
    const char            *identity_key_file;  /* Identity keyring file (--identity-key-file / SP_IDENTITY_KEY_FILE) */
    const char            *result_secret;      /* Receipt keyring/secret (--result-key / ARK_RESULT_SECRET) */
    const char            *result_key_file;    /* Receipt keyring file (--result-key-file / SP_RESULT_KEY_FILE) */
    const char            *owner_file;         /* Owner mark JSON file (--owner-file / SP_OWNER_FILE) */
    const char            *limit_file;         /* OnlineLimit hot-reload JSON file (--limit-file / ARK_ONLINE_LIMIT_FILE) */
    const char            *redis_url;          /* Redis/Valkey URL (--redis-url / REDIS_URL) */
    const char            *redis_password_file;/* Redis/Valkey password file (--redis-password-file / SP_REDIS_PASSWORD_FILE) */
    const char            *disk_persist_dir;   /* Atomic local disk persist dir (--disk-persist / ARK_PERSIST_DIR) */
    const char            *node_id;            /* Node identifier (--node-id, default "node-1") */
    const char            *build_tag;          /* Client build tag returned by /client-build & /healthz (--build-tag / SP_CLIENT_BUILD) */
    const char            *versions_csv;       /* Enabled official versions CSV or "all" (--versions / SP_VERSIONS) */
    const char            *version_default;    /* Default lobby version id (--version-default / SP_VERSION_DEFAULT) */
    int64_t                version_vote_ms;    /* Version switch vote timeout ms (0 -> 60000) */
    int64_t                version_retry_ms;   /* Cooldown after declined/expired vote ms (0 -> 5000) */
    double                 timer_scale;        /* Optional live-match phase timer scale (0 -> 1.0) */
    bool                   client_build_mode;  /* Serve public/build/index.html for / when SP_CLIENT=build */
    bool                   allow_healthz_on_all_roles; /* Default false: ingress/game-node return 404 on /healthz */
} ShServerConfig;

typedef struct ShServerStats {
    uint32_t active_conns;
    uint32_t ws_conns;
    uint32_t cluster_conns;
    uint32_t online;
    uint32_t rooms;
    uint32_t listed_rooms;
    uint32_t queue_entries;
    uint32_t active_matches;
    bool     data_loaded;
    uint32_t stages;
    uint32_t chess;
    uint64_t total_accepted;
    uint64_t rx_frames;
    uint64_t tx_frames;
    uint64_t rx_bytes;
    uint64_t tx_bytes;
    uint64_t dropped_snaps;
    uint64_t rate_drops;
    uint64_t abuse_closes;
    uint64_t backpressure_closes;
    uint64_t heartbeat_closes;
    uint64_t http_requests;
    uint64_t static_files_served;
    uint64_t rss_kb;
    int64_t  uptime_ms;
} ShServerStats;

/* =========================================================================
 * Server Lifecycle & Event Loop
 * ========================================================================= */

/* Initializes a ShServerConfig with sensible defaults. */
SH_API void sh_server_config_default(ShServerConfig *cfg);

/* Allocates and initializes server state (epoll, slab pool, lobby, matchmaker, stateDelta). */
SH_API ShServer *sh_server_create(const ShServerConfig *cfg);

/* Cleanly closes all active sockets, frees slab pools and subsystems. */
SH_API void sh_server_destroy(ShServer *srv);

/* Creates listening TCP socket (SO_REUSEADDR, optional SO_REUSEPORT, TCP_NODELAY),
 * binds, listens, and registers with epoll. Returns 0 on success, -1 on error. */
SH_API int sh_server_listen(ShServer *srv);

/* Returns the actual bound TCP port (useful when cfg.port == 0). */
SH_API uint16_t sh_server_port(const ShServer *srv);

/* Runs a single epoll_wait step with timeout_ms. Returns >= 0 on success, -1 on fatal error. */
SH_API int sh_server_step(ShServer *srv, int timeout_ms);

/* Runs the reactor loop until sh_server_stop() is invoked. Returns 0 on clean exit. */
SH_API int sh_server_run(ShServer *srv);

/* Thread-safe / signal-safe request to stop sh_server_run() immediately via eventfd wakeup. */
SH_API void sh_server_stop(ShServer *srv);

/* Populates a telemetry snapshot (including live RSS from /proc/self/statm). */
SH_API void sh_server_get_stats(const ShServer *srv, ShServerStats *out_stats);

/* Direct subsystem accessors (owned by ShServer). */
SH_API ShLobby      *sh_server_lobby(ShServer *srv);
SH_API ShMatchmaker *sh_server_matchmaker(ShServer *srv);
SH_API ShStateDelta *sh_server_state_delta(ShServer *srv);

/* Thread-safe immediate OnlineLimit hot-reload trigger (wakes epoll reactor). */
SH_API void          sh_server_poll_online_limit(ShServer *srv);

/* =========================================================================
 * Zero-Alloc WebSocket Messaging & Single-Buffer Broadcast
 * ========================================================================= */

/* Sends a single UTF-8 TEXT frame to conn_id, enforcing snap_drop_bytes and hard_buffer_bytes. */
SH_API bool sh_server_send_text(
    ShServer *srv, uint32_t conn_id, const char *utf8, size_t len, bool droppable_snap);

/* Encodes the RFC 6455 TEXT frame ONCE into a shared scratch buffer and fans it out to
 * all valid target conn_ids via writev / TX ring enqueue. Returns count of recipients queued. */
SH_API uint32_t sh_server_broadcast_text(
    ShServer *srv, const uint32_t *conn_ids, uint32_t count,
    const char *utf8, size_t len, bool droppable_snap);

/* Sends an RFC 6455 CLOSE frame (if ws_code >= 1000) and closes conn_id cleanly. */
SH_API bool sh_server_close_conn(
    ShServer *srv, uint32_t conn_id, uint16_t ws_code, const char *reason);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_SERVER_H */
