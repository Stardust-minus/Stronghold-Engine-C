#ifndef STRONGHOLD_SH_PERSIST_H
#define STRONGHOLD_SH_PERSIST_H

/* =========================================================================
 * sh_persist.h — Zero-Dependency Pure-C23 Redis/Valkey RESP2 TCP Client &
 *                Stronghold Protocol Persistence Layer (Redis + Atomic Disk)
 *
 * Implements:
 *   1. ShRedisClient: Zero-dependency RESP2 encoder, streaming parser, and
 *      TCP client (SO_RCVTIMEO/SO_SNDTIMEO, TCP_NODELAY, binary-safe args).
 *   2. ShPersister: Dual-backend persistence matching server/persist/ key
 *      layout (<prefix>lobby, <prefix>lobby:sessions, <prefix>lobby:rooms,
 *      <prefix>cp:<id>, default prefix "sp:", default TTL 25h = 90000000ms)
 *      with crash-safe atomic local disk fallback (tmp.<pid> + fsync + rename).
 * ========================================================================= */

#include "stronghold/sh_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Constants & Defaults
 * ========================================================================= */

#define SH_PERSIST_DEFAULT_PREFIX       "sp:"
#define SH_PERSIST_TTL_MS               INT64_C(90000000)          /* 25 hours */
#define SH_PERSIST_MAX_CHECKPOINT_BYTES (64u * 1024u * 1024u)      /* 64 MiB */

#define SH_REDIS_DEFAULT_PORT           6379u
#define SH_REDIS_DEFAULT_TIMEOUT_MS     5000u
#define SH_REDIS_HOST_MAX               256u
#define SH_REDIS_USER_MAX               128u
#define SH_REDIS_PASS_MAX               256u
#define SH_REDIS_MAX_BULK_BYTES         (64u * 1024u * 1024u)      /* 64 MiB */
#define SH_REDIS_MAX_ARRAY_LEN          (1024u * 1024u)
#define SH_REDIS_MAX_DEPTH              16u
#define SH_REDIS_ERR_BUF_SIZE           256u
#define SH_PERSIST_PREFIX_MAX           64u
#define SH_PERSIST_PATH_MAX             1024u

/* =========================================================================
 * Error Codes & Common Types
 * ========================================================================= */

typedef enum ShPersistErr {
    SH_PERSIST_OK               = 0,
    SH_PERSIST_ERR_INVALID      = -1,   /* Invalid argument, malformed URL, or bad key */
    SH_PERSIST_ERR_NOMEM        = -2,   /* Heap allocation failure */
    SH_PERSIST_ERR_CONNECT      = -3,   /* DNS lookup or TCP connect failure */
    SH_PERSIST_ERR_IO           = -4,   /* Socket or filesystem I/O error / EOF */
    SH_PERSIST_ERR_TIMEOUT      = -5,   /* Socket send/recv/connect timeout */
    SH_PERSIST_ERR_PROTO        = -6,   /* Malformed RESP2 framing or unexpected reply type */
    SH_PERSIST_ERR_REDIS        = -7,   /* Server returned a RESP2 '-' error reply */
    SH_PERSIST_ERR_NOT_FOUND    = -8,   /* Key, field, or checkpoint does not exist */
    SH_PERSIST_ERR_TOO_LARGE    = -9,   /* Payload exceeds SH_PERSIST_MAX_CHECKPOINT_BYTES */
    SH_PERSIST_ERR_UNCONFIGURED = -10   /* Neither redis_url nor disk_dir is configured */
} ShPersistErr;

typedef enum ShPersistBackend {
    SH_PERSIST_BACKEND_NONE  = 0,
    SH_PERSIST_BACKEND_REDIS = 1,
    SH_PERSIST_BACKEND_DISK  = 2
} ShPersistBackend;

/* Binary-safe key/value pair returned by HGETALL and load_all_* calls.
 * Both key and val are heap-allocated and always NUL-terminated at [len]. */
typedef struct ShPersistKv {
    char    *key;
    size_t   key_len;
    uint8_t *val;
    size_t   val_len;
} ShPersistKv;

SH_API const char *sh_persist_err_str(int err);
SH_API void        sh_persist_free(void *ptr);
SH_API void        sh_persist_kv_list_free(ShPersistKv *items, size_t count);

/* =========================================================================
 * Part 1: Zero-Dependency RESP2 Codec & TCP Client (ShRedisClient)
 * ========================================================================= */

typedef struct ShRedisUrl {
    char     host[SH_REDIS_HOST_MAX];
    uint16_t port;
    int      db;
    bool     has_auth;
    char     username[SH_REDIS_USER_MAX];
    char     password[SH_REDIS_PASS_MAX];
} ShRedisUrl;

/* Parses redis://[user:pass@]host[:port][/db] or redis://[:pass@]host[:port][/db]
 * (also accepts valkey:// scheme and bracketed IPv6 hosts).
 * Supports percent-decoding in user/password. Returns SH_PERSIST_OK or negative error. */
SH_API int sh_redis_parse_url(const char *url, ShRedisUrl *out_url);

typedef enum ShRespType {
    SH_RESP_NIL    = 0,  /* $-1\r\n or *-1\r\n */
    SH_RESP_SIMPLE = 1,  /* +Simple\r\n */
    SH_RESP_ERROR  = 2,  /* -Error\r\n */
    SH_RESP_INT    = 3,  /* :Integer\r\n */
    SH_RESP_BULK   = 4,  /* $len\r\n<bytes>\r\n (binary-safe, NUL-terminated at str[len]) */
    SH_RESP_ARRAY  = 5   /* *count\r\n<elem>... */
} ShRespType;

typedef struct ShRespValue {
    ShRespType          type;
    int64_t             integer;
    char               *str;
    size_t              len;
    struct ShRespValue *elems;
    size_t              count;
} ShRespValue;

SH_API void sh_resp_value_free(ShRespValue *val);

/* Encodes a RESP2 command array (*argc\r\n$len\r\n<arg>\r\n...) into a newly
 * allocated buffer (*out_buf, free with sh_persist_free).
 * If argv_len is NULL, uses strlen(argv[i]) for each argument. */
SH_API int sh_resp_encode_cmd(size_t argc,
                              const char *const *argv,
                              const size_t *argv_len,
                              uint8_t **out_buf,
                              size_t *out_len);

/* O(N) incremental streaming RESP2 parser. Handles arbitrary chunk splits,
 * embedded NUL bytes, nested arrays, nil bulk/array, and payloads up to 64 MiB. */
typedef struct ShRespParser ShRespParser;

SH_API ShRespParser *sh_resp_parser_create(void);
SH_API void          sh_resp_parser_reset(ShRespParser *p);
SH_API void          sh_resp_parser_destroy(ShRespParser *p);

/* Feeds up to len bytes into the parser. Sets *out_consumed to bytes processed.
 * Returns:
 *   1  when a complete reply was parsed into *out_val (caller frees via sh_resp_value_free)
 *   0  when more input bytes are required
 *  <0  (ShPersistErr) on protocol error or allocation failure */
SH_API int sh_resp_parser_feed(ShRespParser *p,
                               const uint8_t *data,
                               size_t len,
                               size_t *out_consumed,
                               ShRespValue *out_val);

typedef struct ShRedisClient ShRedisClient;

/* Creates a client configured with socket timeout_ms (0 -> SH_REDIS_DEFAULT_TIMEOUT_MS). */
SH_API ShRedisClient *sh_redis_create(uint32_t timeout_ms);
SH_API void           sh_redis_destroy(ShRedisClient *cli);

/* Connects to host:port with TCP_NODELAY and SO_RCVTIMEO/SO_SNDTIMEO. */
SH_API int            sh_redis_connect(ShRedisClient *cli, const char *host, uint16_t port);

/* Parses URL, connects TCP socket, and runs AUTH / SELECT automatically if specified. */
SH_API int            sh_redis_connect_url(ShRedisClient *cli, const char *url);

SH_API void           sh_redis_close(ShRedisClient *cli);
SH_API bool           sh_redis_is_connected(const ShRedisClient *cli);
SH_API const char    *sh_redis_last_error(const ShRedisClient *cli);

/* Sends an arbitrary binary-safe RESP2 command and reads a single reply.
 * On RESP2 '-' error replies, stores error text in sh_redis_last_error(),
 * populates out_reply->type == SH_RESP_ERROR, and returns SH_PERSIST_OK. */
SH_API int sh_redis_command_argv(ShRedisClient *cli,
                                 size_t argc,
                                 const char *const *argv,
                                 const size_t *argv_len,
                                 ShRespValue *out_reply);

/* Typed Redis/Valkey commands. Return SH_PERSIST_OK on success,
 * SH_PERSIST_ERR_NOT_FOUND on nil bulk replies, SH_PERSIST_ERR_REDIS on '-' errors. */
SH_API int sh_redis_auth(ShRedisClient *cli, const char *username, const char *password);
SH_API int sh_redis_select(ShRedisClient *cli, int db);
SH_API int sh_redis_ping(ShRedisClient *cli);
SH_API int sh_redis_set_px(ShRedisClient *cli,
                           const char *key,
                           const void *val,
                           size_t val_len,
                           int64_t ttl_ms);
SH_API int sh_redis_get(ShRedisClient *cli,
                        const char *key,
                        uint8_t **out_val,
                        size_t *out_len);
SH_API int sh_redis_del(ShRedisClient *cli, const char *key, int64_t *out_deleted);
SH_API int sh_redis_hset(ShRedisClient *cli,
                         const char *key,
                         const char *field,
                         const void *val,
                         size_t val_len,
                         int64_t *out_added);
SH_API int sh_redis_hget(ShRedisClient *cli,
                         const char *key,
                         const char *field,
                         uint8_t **out_val,
                         size_t *out_len);
SH_API int sh_redis_hgetall(ShRedisClient *cli,
                            const char *key,
                            ShPersistKv **out_items,
                            size_t *out_count);
SH_API int sh_redis_hdel(ShRedisClient *cli,
                         const char *key,
                         const char *field,
                         int64_t *out_deleted);
SH_API int sh_redis_pexpire(ShRedisClient *cli,
                            const char *key,
                            int64_t ttl_ms,
                            bool *out_applied);

/* =========================================================================
 * Part 2: Stronghold Protocol Persistence Layer (ShPersister)
 * ========================================================================= */

typedef struct ShPersisterConfig {
    const char *redis_url;        /* Optional: redis://[:pass@]host[:port][/db] */
    const char *disk_dir;         /* Optional: atomic local disk directory */
    const char *prefix;           /* Key prefix (NULL/"" -> "sp:") */
    int64_t     ttl_ms;           /* Key TTL in ms (<= 0 -> SH_PERSIST_TTL_MS = 90000000) */
    uint32_t    timeout_ms;       /* Redis TCP timeout in ms (0 -> SH_REDIS_DEFAULT_TIMEOUT_MS) */
    bool        fallback_to_disk; /* When both redis_url & disk_dir are set, fall back on Redis error */
} ShPersisterConfig;

typedef struct ShPersister ShPersister;

SH_API void         sh_persister_config_default(ShPersisterConfig *cfg);
SH_API ShPersister *sh_persister_create(const ShPersisterConfig *cfg);
SH_API void         sh_persister_destroy(ShPersister *p);

SH_API ShPersistBackend sh_persister_backend(const ShPersister *p);
SH_API bool             sh_persister_is_redis_connected(const ShPersister *p);
SH_API const char      *sh_persister_last_error(const ShPersister *p);
SH_API int              sh_persister_ping(ShPersister *p);

/* Lobby head: <prefix>lobby -> {"v":1,"kind":"local|cluster","savedAt":<ms>}
 * If kind is NULL/empty, defaults to "local". If saved_at_ms <= 0, uses current UTC ms. */
SH_API int sh_persister_save_lobby_head(ShPersister *p, const char *kind, int64_t saved_at_ms);
SH_API int sh_persister_load_lobby_head(ShPersister *p, char **out_json, size_t *out_len);

/* Lobby sessions hash: <prefix>lobby:sessions (playerId -> JSON sessionDoc) */
SH_API int sh_persister_save_session(ShPersister *p,
                                     const char *player_id,
                                     const char *json,
                                     size_t json_len);
SH_API int sh_persister_del_session(ShPersister *p, const char *player_id);
SH_API int sh_persister_load_all_sessions(ShPersister *p,
                                          ShPersistKv **out_items,
                                          size_t *out_count);

/* Lobby rooms hash: <prefix>lobby:rooms (roomCode -> JSON roomDoc) */
SH_API int sh_persister_save_room(ShPersister *p,
                                  const char *room_code,
                                  const char *json,
                                  size_t json_len);
SH_API int sh_persister_del_room(ShPersister *p, const char *room_code);
SH_API int sh_persister_load_all_rooms(ShPersister *p,
                                       ShPersistKv **out_items,
                                       size_t *out_count);

/* Match checkpoints: <prefix>cp:<id> (binary-safe or JSON, up to 64 MiB) */
SH_API int sh_persister_save_checkpoint(ShPersister *p,
                                        const char *cp_id,
                                        const void *data,
                                        size_t data_len);
SH_API int sh_persister_load_checkpoint(ShPersister *p,
                                        const char *cp_id,
                                        uint8_t **out_data,
                                        size_t *out_len);
SH_API int sh_persister_del_checkpoint(ShPersister *p, const char *cp_id);

#ifdef __cplusplus
}
#endif

#endif /* STRONGHOLD_SH_PERSIST_H */
