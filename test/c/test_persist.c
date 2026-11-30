#define _GNU_SOURCE

#include "stronghold/sh_persist.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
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

#define ASSERT_STREQ(a, b, msg) do { \
    const char *_a = (a), *_b = (b); \
    if (_a && _b && strcmp(_a, _b) == 0) { g_pass++; } \
    else { \
        g_fail++; \
        fprintf(stderr, "FAIL [%s:%d]: %s (got '%s', expected '%s')\n", \
                __FILE__, __LINE__, (msg), _a ? _a : "(null)", _b ? _b : "(null)"); \
    } \
} while (0)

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

static void rm_rf_tmp(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (d) {
            struct dirent *de;
            while ((de = readdir(d)) != NULL) {
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
                char child[1024];
                int n = snprintf(child, sizeof(child), "%s/%s", path, de->d_name);
                if (n > 0 && (size_t)n < sizeof(child)) {
                    rm_rf_tmp(child);
                }
            }
            closedir(d);
        }
        (void)rmdir(path);
    } else {
        (void)unlink(path);
    }
}

/* =========================================================================
 * Embedded In-Process Mock RESP2 TCP Server (Loopback Ephemeral Port)
 * ========================================================================= */

typedef struct MockHashField {
    char    *field;
    size_t   field_len;
    uint8_t *val;
    size_t   val_len;
} MockHashField;

typedef struct MockEntry {
    int            db;
    char          *key;
    size_t         key_len;
    bool           is_hash;
    uint8_t       *str_val;
    size_t         str_len;
    MockHashField *fields;
    size_t         field_count;
    int64_t        ttl_ms;
} MockEntry;

typedef struct MockRedisServer {
    int            listen_fd;
    uint16_t       port;
    atomic_bool    stop_flag;
    pthread_t      thread;
    pthread_mutex_t mu;
    char           required_user[64];
    char           required_pass[64];
    MockEntry     *entries;
    size_t         entry_count;
    size_t         entry_cap;
} MockRedisServer;

static void mock_entry_clear(MockEntry *e) {
    free(e->key);
    free(e->str_val);
    for (size_t i = 0; i < e->field_count; i++) {
        free(e->fields[i].field);
        free(e->fields[i].val);
    }
    free(e->fields);
    memset(e, 0, sizeof(*e));
}

static MockEntry *mock_find_entry(MockRedisServer *s, int db, const char *key, size_t klen) {
    for (size_t i = 0; i < s->entry_count; i++) {
        MockEntry *e = &s->entries[i];
        if (e->db == db && e->key_len == klen && memcmp(e->key, key, klen) == 0) {
            return e;
        }
    }
    return NULL;
}

static MockEntry *mock_get_or_create_entry(MockRedisServer *s, int db, const char *key, size_t klen, bool is_hash) {
    MockEntry *e = mock_find_entry(s, db, key, klen);
    if (e) {
        if (e->is_hash != is_hash) {
            int saved_db = e->db;
            char *kcopy = (char *)malloc(klen + 1u);
            memcpy(kcopy, key, klen);
            kcopy[klen] = '\0';
            mock_entry_clear(e);
            e->db = saved_db;
            e->key = kcopy;
            e->key_len = klen;
            e->is_hash = is_hash;
            e->ttl_ms = -1;
        }
        return e;
    }
    if (s->entry_count == s->entry_cap) {
        size_t ncap = s->entry_cap ? (s->entry_cap * 2u) : 32u;
        MockEntry *ne = (MockEntry *)realloc(s->entries, ncap * sizeof(MockEntry));
        if (!ne) return NULL;
        s->entries = ne;
        s->entry_cap = ncap;
    }
    e = &s->entries[s->entry_count++];
    memset(e, 0, sizeof(*e));
    e->db = db;
    e->key = (char *)malloc(klen + 1u);
    memcpy(e->key, key, klen);
    e->key[klen] = '\0';
    e->key_len = klen;
    e->is_hash = is_hash;
    e->ttl_ms = -1;
    return e;
}

static bool mock_delete_entry(MockRedisServer *s, int db, const char *key, size_t klen) {
    for (size_t i = 0; i < s->entry_count; i++) {
        MockEntry *e = &s->entries[i];
        if (e->db == db && e->key_len == klen && memcmp(e->key, key, klen) == 0) {
            mock_entry_clear(e);
            if (i + 1u < s->entry_count) {
                s->entries[i] = s->entries[s->entry_count - 1u];
            }
            s->entry_count--;
            return true;
        }
    }
    return false;
}

static bool mock_inspect_key(MockRedisServer *s, int db, const char *key, bool *out_is_hash, int64_t *out_ttl_ms) {
    pthread_mutex_lock(&s->mu);
    MockEntry *e = mock_find_entry(s, db, key, strlen(key));
    bool found = (e != NULL);
    if (found) {
        if (out_is_hash) *out_is_hash = e->is_hash;
        if (out_ttl_ms) *out_ttl_ms = e->ttl_ms;
    }
    pthread_mutex_unlock(&s->mu);
    return found;
}

static bool send_all_fd(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, p + off, len - off, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        off += (size_t)n;
    }
    return true;
}

static bool send_simple(int fd, const char *s) {
    char buf[256];
    int n = snprintf(buf, sizeof(buf), "+%s\r\n", s);
    return n > 0 && send_all_fd(fd, buf, (size_t)n);
}

static bool send_err(int fd, const char *s) {
    char buf[256];
    int n = snprintf(buf, sizeof(buf), "-%s\r\n", s);
    return n > 0 && send_all_fd(fd, buf, (size_t)n);
}

static bool send_int(int fd, int64_t v) {
    char buf[64];
    int n = snprintf(buf, sizeof(buf), ":%" PRId64 "\r\n", v);
    return n > 0 && send_all_fd(fd, buf, (size_t)n);
}

static bool send_bulk(int fd, const void *data, size_t len) {
    char hdr[64];
    int n = snprintf(hdr, sizeof(hdr), "$%zu\r\n", len);
    if (n <= 0 || !send_all_fd(fd, hdr, (size_t)n)) return false;
    if (len > 0 && !send_all_fd(fd, data, len)) return false;
    return send_all_fd(fd, "\r\n", 2u);
}

static bool send_nil(int fd) {
    return send_all_fd(fd, "$-1\r\n", 5u);
}

static bool cmd_eq(const ShRespValue *v, const char *name) {
    size_t n = strlen(name);
    return (v->type == SH_RESP_BULK || v->type == SH_RESP_SIMPLE) &&
           v->str && v->len == n && strncasecmp(v->str, name, n) == 0;
}

static bool mock_handle_cmd(MockRedisServer *s, int fd, const ShRespValue *cmd, bool *authed, int *cur_db) {
    if (cmd->type != SH_RESP_ARRAY || cmd->count == 0) {
        return send_err(fd, "ERR expected array command");
    }

    const ShRespValue *op = &cmd->elems[0];

    if (cmd_eq(op, "AUTH")) {
        if (s->required_pass[0] == '\0') return send_simple(fd, "OK");
        if (cmd->count == 2) {
            const char *pw = cmd->elems[1].str ? cmd->elems[1].str : "";
            if (strcmp(pw, s->required_pass) == 0) {
                *authed = true;
                return send_simple(fd, "OK");
            }
            return send_err(fd, "WRONGPASS invalid username-password pair");
        }
        if (cmd->count == 3) {
            const char *u = cmd->elems[1].str ? cmd->elems[1].str : "";
            const char *pw = cmd->elems[2].str ? cmd->elems[2].str : "";
            bool user_ok = (s->required_user[0] == '\0' || strcmp(u, s->required_user) == 0);
            if (user_ok && strcmp(pw, s->required_pass) == 0) {
                *authed = true;
                return send_simple(fd, "OK");
            }
            return send_err(fd, "WRONGPASS invalid username-password pair");
        }
        return send_err(fd, "ERR wrong number of arguments for 'AUTH'");
    }

    if (s->required_pass[0] != '\0' && !*authed) {
        return send_err(fd, "NOAUTH Authentication required.");
    }

    if (cmd_eq(op, "PING")) {
        if (cmd->count >= 2 && cmd->elems[1].str) {
            return send_bulk(fd, cmd->elems[1].str, cmd->elems[1].len);
        }
        return send_simple(fd, "PONG");
    }

    if (cmd_eq(op, "SELECT")) {
        if (cmd->count != 2 || !cmd->elems[1].str) return send_err(fd, "ERR bad SELECT");
        int db = atoi(cmd->elems[1].str);
        if (db < 0 || db > 15) return send_err(fd, "ERR DB index is out of range");
        *cur_db = db;
        return send_simple(fd, "OK");
    }

    if (cmd_eq(op, "ERRTEST")) {
        return send_err(fd, "ERR simulated server failure");
    }

    if (cmd_eq(op, "SET")) {
        if (cmd->count < 3) return send_err(fd, "ERR wrong number of arguments for 'SET'");
        int64_t ttl_ms = -1;
        if (cmd->count == 5) {
            if (!cmd_eq(&cmd->elems[3], "PX")) return send_err(fd, "ERR unsupported SET option");
            ttl_ms = strtoll(cmd->elems[4].str, NULL, 10);
        } else if (cmd->count != 3) {
            return send_err(fd, "ERR syntax error");
        }
        pthread_mutex_lock(&s->mu);
        MockEntry *e = mock_get_or_create_entry(s, *cur_db, cmd->elems[1].str, cmd->elems[1].len, false);
        free(e->str_val);
        e->str_len = cmd->elems[2].len;
        e->str_val = (uint8_t *)malloc(e->str_len + 1u);
        if (e->str_len > 0) memcpy(e->str_val, cmd->elems[2].str, e->str_len);
        e->str_val[e->str_len] = '\0';
        e->ttl_ms = ttl_ms;
        pthread_mutex_unlock(&s->mu);
        return send_simple(fd, "OK");
    }

    if (cmd_eq(op, "GET")) {
        if (cmd->count != 2) return send_err(fd, "ERR wrong number of arguments for 'GET'");
        pthread_mutex_lock(&s->mu);
        MockEntry *e = mock_find_entry(s, *cur_db, cmd->elems[1].str, cmd->elems[1].len);
        if (!e) {
            pthread_mutex_unlock(&s->mu);
            return send_nil(fd);
        }
        if (e->is_hash) {
            pthread_mutex_unlock(&s->mu);
            return send_err(fd, "WRONGTYPE Operation against a key holding the wrong kind of value");
        }
        uint8_t *copy = (uint8_t *)malloc(e->str_len + 1u);
        size_t clen = e->str_len;
        if (clen > 0) memcpy(copy, e->str_val, clen);
        pthread_mutex_unlock(&s->mu);
        bool ok = send_bulk(fd, copy, clen);
        free(copy);
        return ok;
    }

    if (cmd_eq(op, "DEL")) {
        if (cmd->count < 2) return send_err(fd, "ERR wrong number of arguments for 'DEL'");
        int64_t removed = 0;
        pthread_mutex_lock(&s->mu);
        for (size_t i = 1; i < cmd->count; i++) {
            if (mock_delete_entry(s, *cur_db, cmd->elems[i].str, cmd->elems[i].len)) {
                removed++;
            }
        }
        pthread_mutex_unlock(&s->mu);
        return send_int(fd, removed);
    }

    if (cmd_eq(op, "HSET")) {
        if (cmd->count != 4) return send_err(fd, "ERR wrong number of arguments for 'HSET'");
        pthread_mutex_lock(&s->mu);
        MockEntry *e = mock_get_or_create_entry(s, *cur_db, cmd->elems[1].str, cmd->elems[1].len, true);
        const char *fld = cmd->elems[2].str;
        size_t flen = cmd->elems[2].len;
        int64_t added = 0;
        MockHashField *found = NULL;
        for (size_t i = 0; i < e->field_count; i++) {
            if (e->fields[i].field_len == flen && memcmp(e->fields[i].field, fld, flen) == 0) {
                found = &e->fields[i];
                break;
            }
        }
        if (found) {
            free(found->val);
            found->val_len = cmd->elems[3].len;
            found->val = (uint8_t *)malloc(found->val_len + 1u);
            if (found->val_len > 0) memcpy(found->val, cmd->elems[3].str, found->val_len);
            found->val[found->val_len] = '\0';
        } else {
            MockHashField *nf = (MockHashField *)realloc(e->fields, (e->field_count + 1u) * sizeof(MockHashField));
            e->fields = nf;
            MockHashField *slot = &e->fields[e->field_count++];
            slot->field = (char *)malloc(flen + 1u);
            memcpy(slot->field, fld, flen);
            slot->field[flen] = '\0';
            slot->field_len = flen;
            slot->val_len = cmd->elems[3].len;
            slot->val = (uint8_t *)malloc(slot->val_len + 1u);
            if (slot->val_len > 0) memcpy(slot->val, cmd->elems[3].str, slot->val_len);
            slot->val[slot->val_len] = '\0';
            added = 1;
        }
        pthread_mutex_unlock(&s->mu);
        return send_int(fd, added);
    }

    if (cmd_eq(op, "HGET")) {
        if (cmd->count != 3) return send_err(fd, "ERR wrong number of arguments for 'HGET'");
        pthread_mutex_lock(&s->mu);
        MockEntry *e = mock_find_entry(s, *cur_db, cmd->elems[1].str, cmd->elems[1].len);
        if (!e) {
            pthread_mutex_unlock(&s->mu);
            return send_nil(fd);
        }
        if (!e->is_hash) {
            pthread_mutex_unlock(&s->mu);
            return send_err(fd, "WRONGTYPE Operation against a key holding the wrong kind of value");
        }
        for (size_t i = 0; i < e->field_count; i++) {
            if (e->fields[i].field_len == cmd->elems[2].len &&
                memcmp(e->fields[i].field, cmd->elems[2].str, cmd->elems[2].len) == 0) {
                size_t vlen = e->fields[i].val_len;
                uint8_t *copy = (uint8_t *)malloc(vlen + 1u);
                if (vlen > 0) memcpy(copy, e->fields[i].val, vlen);
                pthread_mutex_unlock(&s->mu);
                bool ok = send_bulk(fd, copy, vlen);
                free(copy);
                return ok;
            }
        }
        pthread_mutex_unlock(&s->mu);
        return send_nil(fd);
    }

    if (cmd_eq(op, "HGETALL")) {
        if (cmd->count != 2) return send_err(fd, "ERR wrong number of arguments for 'HGETALL'");
        pthread_mutex_lock(&s->mu);
        MockEntry *e = mock_find_entry(s, *cur_db, cmd->elems[1].str, cmd->elems[1].len);
        if (!e) {
            pthread_mutex_unlock(&s->mu);
            return send_all_fd(fd, "*0\r\n", 4u);
        }
        if (!e->is_hash) {
            pthread_mutex_unlock(&s->mu);
            return send_err(fd, "WRONGTYPE Operation against a key holding the wrong kind of value");
        }
        char hdr[64];
        int hn = snprintf(hdr, sizeof(hdr), "*%zu\r\n", e->field_count * 2u);
        bool ok = (hn > 0 && send_all_fd(fd, hdr, (size_t)hn));
        for (size_t i = 0; ok && i < e->field_count; i++) {
            ok = send_bulk(fd, e->fields[i].field, e->fields[i].field_len) &&
                 send_bulk(fd, e->fields[i].val, e->fields[i].val_len);
        }
        pthread_mutex_unlock(&s->mu);
        return ok;
    }

    if (cmd_eq(op, "HDEL")) {
        if (cmd->count < 3) return send_err(fd, "ERR wrong number of arguments for 'HDEL'");
        int64_t removed = 0;
        pthread_mutex_lock(&s->mu);
        MockEntry *e = mock_find_entry(s, *cur_db, cmd->elems[1].str, cmd->elems[1].len);
        if (e && e->is_hash) {
            for (size_t a = 2; a < cmd->count; a++) {
                for (size_t i = 0; i < e->field_count; i++) {
                    if (e->fields[i].field_len == cmd->elems[a].len &&
                        memcmp(e->fields[i].field, cmd->elems[a].str, cmd->elems[a].len) == 0) {
                        free(e->fields[i].field);
                        free(e->fields[i].val);
                        if (i + 1u < e->field_count) {
                            e->fields[i] = e->fields[e->field_count - 1u];
                        }
                        e->field_count--;
                        removed++;
                        break;
                    }
                }
            }
        }
        pthread_mutex_unlock(&s->mu);
        return send_int(fd, removed);
    }

    if (cmd_eq(op, "PEXPIRE")) {
        if (cmd->count != 3) return send_err(fd, "ERR wrong number of arguments for 'PEXPIRE'");
        int64_t ttl = strtoll(cmd->elems[2].str, NULL, 10);
        int64_t applied = 0;
        pthread_mutex_lock(&s->mu);
        MockEntry *e = mock_find_entry(s, *cur_db, cmd->elems[1].str, cmd->elems[1].len);
        if (e) {
            e->ttl_ms = ttl;
            applied = 1;
        }
        pthread_mutex_unlock(&s->mu);
        return send_int(fd, applied);
    }

    return send_err(fd, "ERR unknown command");
}

static void mock_serve_conn(MockRedisServer *s, int cfd) {
    int one = 1;
    (void)setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    ShRespParser *parser = sh_resp_parser_create();
    uint8_t buf[16384];
    bool authed = (s->required_pass[0] == '\0');
    int cur_db = 0;

    while (!atomic_load(&s->stop_flag)) {
        struct pollfd pfd;
        pfd.fd = cfd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int prc = poll(&pfd, 1, 50);
        if (prc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (prc == 0) continue;

        ssize_t n = recv(cfd, buf, sizeof(buf), 0);
        if (n <= 0) break;

        size_t off = 0;
        bool alive = true;
        while (off < (size_t)n && alive) {
            size_t consumed = 0;
            ShRespValue cmd;
            memset(&cmd, 0, sizeof(cmd));
            int rc = sh_resp_parser_feed(parser, buf + off, (size_t)n - off, &consumed, &cmd);
            off += consumed;
            if (rc == 1) {
                alive = mock_handle_cmd(s, cfd, &cmd, &authed, &cur_db);
                sh_resp_value_free(&cmd);
            } else if (rc < 0) {
                alive = false;
            } else {
                break;
            }
        }
        if (!alive) break;
    }

    sh_resp_parser_destroy(parser);
    close(cfd);
}

static void *mock_server_thread(void *arg) {
    MockRedisServer *s = (MockRedisServer *)arg;
    while (!atomic_load(&s->stop_flag)) {
        struct pollfd pfd;
        pfd.fd = s->listen_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int prc = poll(&pfd, 1, 50);
        if (prc <= 0) continue;

        int cfd = accept(s->listen_fd, NULL, NULL);
        if (cfd < 0) continue;
        mock_serve_conn(s, cfd);
    }
    return NULL;
}

static bool mock_server_start(MockRedisServer *s, const char *req_user, const char *req_pass) {
    memset(s, 0, sizeof(*s));
    s->listen_fd = -1;
    pthread_mutex_init(&s->mu, NULL);
    atomic_init(&s->stop_flag, false);
    if (req_user) snprintf(s->required_user, sizeof(s->required_user), "%s", req_user);
    if (req_pass) snprintf(s->required_pass, sizeof(s->required_pass), "%s", req_pass);

    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0; /* OS ephemeral port */

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return false;
    }
    if (listen(fd, 16) < 0) {
        close(fd);
        return false;
    }
    socklen_t alen = sizeof(addr);
    if (getsockname(fd, (struct sockaddr *)&addr, &alen) < 0) {
        close(fd);
        return false;
    }

    s->listen_fd = fd;
    s->port = ntohs(addr.sin_port);

    if (pthread_create(&s->thread, NULL, mock_server_thread, s) != 0) {
        close(fd);
        s->listen_fd = -1;
        return false;
    }
    return true;
}

static void mock_server_stop(MockRedisServer *s) {
    atomic_store(&s->stop_flag, true);
    if (s->listen_fd >= 0) {
        shutdown(s->listen_fd, SHUT_RDWR);
    }
    pthread_join(s->thread, NULL);
    if (s->listen_fd >= 0) {
        close(s->listen_fd);
        s->listen_fd = -1;
    }
    for (size_t i = 0; i < s->entry_count; i++) {
        mock_entry_clear(&s->entries[i]);
    }
    free(s->entries);
    s->entries = NULL;
    s->entry_count = 0;
    s->entry_cap = 0;
    pthread_mutex_destroy(&s->mu);
}

/* =========================================================================
 * Test 1: URL Parser
 * ========================================================================= */

static void test_url_parser(void) {
    ShRedisUrl u;

    ASSERT_EQ_INT(sh_redis_parse_url("redis://localhost", &u), SH_PERSIST_OK, "parse minimal redis url");
    ASSERT_STREQ(u.host, "localhost", "default host");
    ASSERT_EQ_INT(u.port, 6379, "default port");
    ASSERT_EQ_INT(u.db, 0, "default db");
    ASSERT_TRUE(!u.has_auth, "no auth by default");

    ASSERT_EQ_INT(sh_redis_parse_url("redis://:s3cr3t@localhost:6380/2", &u), SH_PERSIST_OK, "parse pass+port+db");
    ASSERT_STREQ(u.host, "localhost", "host with auth");
    ASSERT_EQ_INT(u.port, 6380, "custom port");
    ASSERT_EQ_INT(u.db, 2, "custom db");
    ASSERT_TRUE(u.has_auth, "has auth");
    ASSERT_STREQ(u.username, "", "empty username");
    ASSERT_STREQ(u.password, "s3cr3t", "password parsed");

    ASSERT_EQ_INT(sh_redis_parse_url("valkey://alice:p%40ss%3A1@localhost:6391/5", &u), SH_PERSIST_OK, "parse valkey acl+pct");
    ASSERT_STREQ(u.username, "alice", "acl username");
    ASSERT_STREQ(u.password, "p@ss:1", "percent-decoded password");
    ASSERT_EQ_INT(u.port, 6391, "valkey port");
    ASSERT_EQ_INT(u.db, 5, "valkey db");

    ASSERT_EQ_INT(sh_redis_parse_url("redis://[::1]:6399/4", &u), SH_PERSIST_OK, "parse ipv6 loopback");
    ASSERT_STREQ(u.host, "::1", "ipv6 host");
    ASSERT_EQ_INT(u.port, 6399, "ipv6 port");
    ASSERT_EQ_INT(u.db, 4, "ipv6 db");

    ASSERT_EQ_INT(sh_redis_parse_url("http://localhost:6379", &u), SH_PERSIST_ERR_INVALID, "reject http scheme");
    ASSERT_EQ_INT(sh_redis_parse_url("redis://", &u), SH_PERSIST_ERR_INVALID, "reject empty host");
    ASSERT_EQ_INT(sh_redis_parse_url("redis://:@localhost", &u), SH_PERSIST_ERR_INVALID, "reject empty user+pass");
    ASSERT_EQ_INT(sh_redis_parse_url("redis://localhost:0", &u), SH_PERSIST_ERR_INVALID, "reject port 0");
    ASSERT_EQ_INT(sh_redis_parse_url("redis://localhost:70000", &u), SH_PERSIST_ERR_INVALID, "reject port overflow");
    ASSERT_EQ_INT(sh_redis_parse_url("redis://localhost/abc", &u), SH_PERSIST_ERR_INVALID, "reject non-numeric db");
    ASSERT_EQ_INT(sh_redis_parse_url("redis://localhost\r\nPING", &u), SH_PERSIST_ERR_INVALID, "reject crlf injection");
}

/* =========================================================================
 * Test 2: RESP2 Encoder & Streaming Parser (Byte-by-Byte + Coalesced)
 * ========================================================================= */

static void test_resp2_codec(void) {
    /* Encoder with binary NUL byte */
    const char bin_val[5] = { 'a', '\0', 'b', '\r', '\n' };
    const char *argv[3] = { "SET", "k", bin_val };
    const size_t lens[3] = { 3, 1, 5 };
    uint8_t *wire = NULL;
    size_t wire_len = 0;
    ASSERT_EQ_INT(sh_resp_encode_cmd(3, argv, lens, &wire, &wire_len), SH_PERSIST_OK, "encode binary SET");
    const char expected[] = "*3\r\n$3\r\nSET\r\n$1\r\nk\r\n$5\r\na\0b\r\n\r\n";
    ASSERT_EQ_INT(wire_len, sizeof(expected) - 1u, "encoded length matches");
    ASSERT_TRUE(memcmp(wire, expected, wire_len) == 0, "encoded bytes exact match");
    sh_persist_free(wire);

    /* Streaming parser: feed 1 byte at a time across all RESP2 types */
    ShRespParser *p = sh_resp_parser_create();
    ASSERT_TRUE(p != NULL, "parser create");

    const char stream[] =
        "+OK\r\n"
        "-ERR boom\r\n"
        ":-42\r\n"
        "$-1\r\n"
        "$0\r\n\r\n"
        "$5\r\nx\0y\r\n\r\n"
        "*2\r\n*0\r\n*2\r\n+hi\r\n:90000000\r\n"
        "*-1\r\n";
    const size_t stream_len = sizeof(stream) - 1u;

    ShRespValue vals[8];
    memset(vals, 0, sizeof(vals));
    int got = 0;
    for (size_t i = 0; i < stream_len; i++) {
        size_t consumed = 0;
        int rc = sh_resp_parser_feed(p, (const uint8_t *)&stream[i], 1, &consumed, &vals[got]);
        ASSERT_EQ_INT(consumed, 1, "1 byte consumed per byte-feed");
        if (rc == 1) {
            got++;
        } else {
            ASSERT_EQ_INT(rc, 0, "need more bytes without error");
        }
    }
    ASSERT_EQ_INT(got, 8, "parsed all 8 coalesced RESP2 values");
    ASSERT_EQ_INT(vals[0].type, SH_RESP_SIMPLE, "val 0 simple");
    ASSERT_STREQ(vals[0].str, "OK", "val 0 OK");
    ASSERT_EQ_INT(vals[1].type, SH_RESP_ERROR, "val 1 error");
    ASSERT_STREQ(vals[1].str, "ERR boom", "val 1 text");
    ASSERT_EQ_INT(vals[2].type, SH_RESP_INT, "val 2 int");
    ASSERT_EQ_INT(vals[2].integer, -42, "val 2 -42");
    ASSERT_EQ_INT(vals[3].type, SH_RESP_NIL, "val 3 nil bulk");
    ASSERT_EQ_INT(vals[4].type, SH_RESP_BULK, "val 4 empty bulk");
    ASSERT_EQ_INT(vals[4].len, 0, "val 4 len 0");
    ASSERT_EQ_INT(vals[5].type, SH_RESP_BULK, "val 5 binary bulk");
    ASSERT_EQ_INT(vals[5].len, 5, "val 5 len 5");
    ASSERT_TRUE(memcmp(vals[5].str, "x\0y\r\n", 5) == 0, "val 5 binary bytes intact");
    ASSERT_EQ_INT(vals[6].type, SH_RESP_ARRAY, "val 6 nested array");
    ASSERT_EQ_INT(vals[6].count, 2, "val 6 outer len 2");
    ASSERT_EQ_INT(vals[6].elems[0].type, SH_RESP_ARRAY, "val 6[0] empty array");
    ASSERT_EQ_INT(vals[6].elems[0].count, 0, "val 6[0] len 0");
    ASSERT_EQ_INT(vals[6].elems[1].count, 2, "val 6[1] inner len 2");
    ASSERT_STREQ(vals[6].elems[1].elems[0].str, "hi", "val 6[1][0] hi");
    ASSERT_EQ_INT(vals[6].elems[1].elems[1].integer, 90000000, "val 6[1][1] 90000000");
    ASSERT_EQ_INT(vals[7].type, SH_RESP_NIL, "val 7 nil array");

    for (int i = 0; i < got; i++) sh_resp_value_free(&vals[i]);

    /* Malformed inputs must fail cleanly without leaks */
    ShRespValue bad;
    size_t consumed = 0;
    const char *bad1 = "?bogus\r\n";
    ASSERT_EQ_INT(sh_resp_parser_feed(p, (const uint8_t *)bad1, strlen(bad1), &consumed, &bad),
                  SH_PERSIST_ERR_PROTO, "reject invalid prefix");
    const char *bad2 = "$-2\r\n";
    ASSERT_EQ_INT(sh_resp_parser_feed(p, (const uint8_t *)bad2, strlen(bad2), &consumed, &bad),
                  SH_PERSIST_ERR_PROTO, "reject $-2 bulk len");
    const char *bad3 = "$3\r\nabcXX";
    ASSERT_EQ_INT(sh_resp_parser_feed(p, (const uint8_t *)bad3, strlen(bad3), &consumed, &bad),
                  SH_PERSIST_ERR_PROTO, "reject missing bulk CRLF");

    sh_resp_parser_destroy(p);
}

/* =========================================================================
 * Test 3: Direct ShRedisClient Commands over Loopback TCP
 * ========================================================================= */

static void test_redis_client_tcp(void) {
    MockRedisServer srv;
    ASSERT_TRUE(mock_server_start(&srv, "ops", "topsecret"), "start mock RESP2 TCP server");

    ShRedisClient *cli = sh_redis_create(2000);
    ASSERT_TRUE(cli != NULL, "sh_redis_create");

    /* Connect raw and test NOAUTH + WRONGPASS + AUTH */
    ASSERT_EQ_INT(sh_redis_connect(cli, "localhost", srv.port), SH_PERSIST_OK, "connect loopback");
    ASSERT_TRUE(sh_redis_is_connected(cli), "is_connected true");

    ASSERT_EQ_INT(sh_redis_ping(cli), SH_PERSIST_ERR_REDIS, "PING before AUTH -> NOAUTH error");
    ASSERT_TRUE(strstr(sh_redis_last_error(cli), "NOAUTH") != NULL, "last_error contains NOAUTH");

    ASSERT_EQ_INT(sh_redis_auth(cli, "ops", "wrong"), SH_PERSIST_ERR_REDIS, "AUTH wrong pass");
    ASSERT_TRUE(strstr(sh_redis_last_error(cli), "WRONGPASS") != NULL, "last_error contains WRONGPASS");

    ASSERT_EQ_INT(sh_redis_auth(cli, "ops", "topsecret"), SH_PERSIST_OK, "AUTH valid ACL creds");
    ASSERT_EQ_INT(sh_redis_ping(cli), SH_PERSIST_OK, "PING -> PONG");

    /* SELECT DB isolation */
    ASSERT_EQ_INT(sh_redis_select(cli, 1), SH_PERSIST_OK, "SELECT 1");
    ASSERT_EQ_INT(sh_redis_set_px(cli, "iso_key", "db1val", 6, 5000), SH_PERSIST_OK, "SET in db 1");
    ASSERT_EQ_INT(sh_redis_select(cli, 2), SH_PERSIST_OK, "SELECT 2");
    uint8_t *got_val = NULL;
    size_t got_len = 0;
    ASSERT_EQ_INT(sh_redis_get(cli, "iso_key", &got_val, &got_len), SH_PERSIST_ERR_NOT_FOUND, "GET db1 key in db2 -> nil");
    ASSERT_EQ_INT(sh_redis_select(cli, 1), SH_PERSIST_OK, "SELECT 1 again");
    ASSERT_EQ_INT(sh_redis_get(cli, "iso_key", &got_val, &got_len), SH_PERSIST_OK, "GET db1 key in db1");
    ASSERT_EQ_INT(got_len, 6, "db1 val len");
    ASSERT_STREQ((const char *)got_val, "db1val", "db1 val match");
    sh_persist_free(got_val);

    /* Binary-safe SET PX / GET / DEL (with NULs, CRLF, all byte values 0..255) */
    uint8_t bin_blob[512];
    for (size_t i = 0; i < sizeof(bin_blob); i++) bin_blob[i] = (uint8_t)(i & 0xFFu);
    bin_blob[0] = 0x00;
    bin_blob[1] = '\r';
    bin_blob[2] = '\n';
    bin_blob[3] = 0x00;

    ASSERT_EQ_INT(sh_redis_set_px(cli, "bin:payload", bin_blob, sizeof(bin_blob), 90000000),
                  SH_PERSIST_OK, "SET PX binary payload");
    ASSERT_EQ_INT(sh_redis_get(cli, "bin:payload", &got_val, &got_len), SH_PERSIST_OK, "GET binary payload");
    ASSERT_EQ_INT(got_len, sizeof(bin_blob), "binary payload length preserved");
    ASSERT_TRUE(memcmp(got_val, bin_blob, sizeof(bin_blob)) == 0, "binary payload byte-exact");
    sh_persist_free(got_val);

    /* Empty bulk string round-trip */
    ASSERT_EQ_INT(sh_redis_set_px(cli, "empty:key", "", 0, 10000), SH_PERSIST_OK, "SET empty value");
    ASSERT_EQ_INT(sh_redis_get(cli, "empty:key", &got_val, &got_len), SH_PERSIST_OK, "GET empty value");
    ASSERT_EQ_INT(got_len, 0, "empty value len 0");
    sh_persist_free(got_val);

    /* DEL existing and missing */
    int64_t deleted = -1;
    ASSERT_EQ_INT(sh_redis_del(cli, "bin:payload", &deleted), SH_PERSIST_OK, "DEL existing");
    ASSERT_EQ_INT(deleted, 1, "DEL count 1");
    ASSERT_EQ_INT(sh_redis_del(cli, "bin:payload", &deleted), SH_PERSIST_OK, "DEL missing");
    ASSERT_EQ_INT(deleted, 0, "DEL count 0");
    ASSERT_EQ_INT(sh_redis_get(cli, "bin:payload", &got_val, &got_len), SH_PERSIST_ERR_NOT_FOUND, "GET deleted -> nil");

    /* HSET / HGET / HGETALL / HDEL / PEXPIRE */
    int64_t added = -1;
    const uint8_t hbin[6] = { '{', 0x00, 'o', 'k', 0x00, '}' };
    ASSERT_EQ_INT(sh_redis_hset(cli, "myhash", "f1", "{\"a\":1}", 7, &added), SH_PERSIST_OK, "HSET f1");
    ASSERT_EQ_INT(added, 1, "HSET new field -> 1");
    ASSERT_EQ_INT(sh_redis_hset(cli, "myhash", "f1", "{\"a\":2}", 7, &added), SH_PERSIST_OK, "HSET overwrite f1");
    ASSERT_EQ_INT(added, 0, "HSET overwrite -> 0");
    ASSERT_EQ_INT(sh_redis_hset(cli, "myhash", "f2", hbin, sizeof(hbin), &added), SH_PERSIST_OK, "HSET binary f2");
    ASSERT_EQ_INT(added, 1, "HSET f2 -> 1");

    ASSERT_EQ_INT(sh_redis_hget(cli, "myhash", "f2", &got_val, &got_len), SH_PERSIST_OK, "HGET binary f2");
    ASSERT_EQ_INT(got_len, sizeof(hbin), "HGET binary len");
    ASSERT_TRUE(memcmp(got_val, hbin, sizeof(hbin)) == 0, "HGET binary exact");
    sh_persist_free(got_val);

    ASSERT_EQ_INT(sh_redis_hget(cli, "myhash", "missing", &got_val, &got_len),
                  SH_PERSIST_ERR_NOT_FOUND, "HGET missing -> nil");

    ShPersistKv *kvs = NULL;
    size_t kv_cnt = 0;
    ASSERT_EQ_INT(sh_redis_hgetall(cli, "myhash", &kvs, &kv_cnt), SH_PERSIST_OK, "HGETALL myhash");
    ASSERT_EQ_INT(kv_cnt, 2, "HGETALL count 2");
    sh_persist_kv_list_free(kvs, kv_cnt);

    ASSERT_EQ_INT(sh_redis_hgetall(cli, "emptyhash", &kvs, &kv_cnt), SH_PERSIST_OK, "HGETALL empty");
    ASSERT_EQ_INT(kv_cnt, 0, "HGETALL empty count 0");
    ASSERT_TRUE(kvs == NULL, "HGETALL empty NULL");

    bool applied = false;
    ASSERT_EQ_INT(sh_redis_pexpire(cli, "myhash", 90000000, &applied), SH_PERSIST_OK, "PEXPIRE existing");
    ASSERT_TRUE(applied, "PEXPIRE applied true");
    ASSERT_EQ_INT(sh_redis_pexpire(cli, "no_such_key", 90000000, &applied), SH_PERSIST_OK, "PEXPIRE missing");
    ASSERT_TRUE(!applied, "PEXPIRE missing false");

    int64_t hdel_n = -1;
    ASSERT_EQ_INT(sh_redis_hdel(cli, "myhash", "f1", &hdel_n), SH_PERSIST_OK, "HDEL f1");
    ASSERT_EQ_INT(hdel_n, 1, "HDEL removed 1");
    ASSERT_EQ_INT(sh_redis_hdel(cli, "myhash", "f1", &hdel_n), SH_PERSIST_OK, "HDEL f1 again");
    ASSERT_EQ_INT(hdel_n, 0, "HDEL removed 0");

    /* Error reply via raw command */
    const char *err_argv[1] = { "ERRTEST" };
    ShRespValue err_reply;
    ASSERT_EQ_INT(sh_redis_command_argv(cli, 1, err_argv, NULL, &err_reply), SH_PERSIST_OK, "ERRTEST wire ok");
    ASSERT_EQ_INT(err_reply.type, SH_RESP_ERROR, "ERRTEST reply is SH_RESP_ERROR");
    ASSERT_TRUE(strstr(err_reply.str, "simulated server failure") != NULL, "ERRTEST reply text");
    ASSERT_TRUE(strstr(sh_redis_last_error(cli), "simulated server failure") != NULL, "last_error updated");
    sh_resp_value_free(&err_reply);

    /* Large binary payload (1 MiB) streaming over TCP */
    const size_t big_len = 1024u * 1024u;
    uint8_t *big = (uint8_t *)malloc(big_len);
    for (size_t i = 0; i < big_len; i++) big[i] = (uint8_t)((i * 31u) ^ (i >> 7));
    ASSERT_EQ_INT(sh_redis_set_px(cli, "big:cp", big, big_len, 60000), SH_PERSIST_OK, "SET 1 MiB binary");
    ASSERT_EQ_INT(sh_redis_get(cli, "big:cp", &got_val, &got_len), SH_PERSIST_OK, "GET 1 MiB binary");
    ASSERT_EQ_INT(got_len, big_len, "1 MiB length match");
    ASSERT_TRUE(memcmp(got_val, big, big_len) == 0, "1 MiB byte-exact match");
    sh_persist_free(got_val);
    free(big);

    sh_redis_destroy(cli);
    mock_server_stop(&srv);
}

/* =========================================================================
 * Test 4: ShPersister Full Round-Trip over Mock Redis TCP
 * ========================================================================= */

static const ShPersistKv *find_kv(const ShPersistKv *items, size_t count, const char *key) {
    size_t klen = strlen(key);
    for (size_t i = 0; i < count; i++) {
        if (items[i].key_len == klen && memcmp(items[i].key, key, klen) == 0) {
            return &items[i];
        }
    }
    return NULL;
}

static void test_persister_redis_roundtrip(void) {
    MockRedisServer srv;
    ASSERT_TRUE(mock_server_start(&srv, NULL, "persistpass"), "start mock Redis for persister");

    char url[256];
    snprintf(url, sizeof(url), "redis://:persistpass@localhost:%u/3", (unsigned)srv.port);

    ShPersisterConfig cfg;
    sh_persister_config_default(&cfg);
    cfg.redis_url = url;
    cfg.timeout_ms = 2000;

    ShPersister *p = sh_persister_create(&cfg);
    ASSERT_TRUE(p != NULL, "sh_persister_create redis");
    ASSERT_EQ_INT(sh_persister_backend(p), SH_PERSIST_BACKEND_REDIS, "active backend is REDIS");
    ASSERT_TRUE(sh_persister_is_redis_connected(p), "redis connected");
    ASSERT_EQ_INT(sh_persister_ping(p), SH_PERSIST_OK, "persister ping ok");

    /* 1. Lobby head */
    ASSERT_EQ_INT(sh_persister_save_lobby_head(p, "cluster", INT64_C(1700000000123)),
                  SH_PERSIST_OK, "save lobby head");
    bool is_hash = true;
    int64_t ttl = 0;
    ASSERT_TRUE(mock_inspect_key(&srv, 3, "sp:lobby", &is_hash, &ttl), "exact key sp:lobby in db 3");
    ASSERT_TRUE(!is_hash, "sp:lobby is string key");
    ASSERT_EQ_INT(ttl, SH_PERSIST_TTL_MS, "sp:lobby TTL == 90000000ms (25h)");

    char *head_json = NULL;
    size_t head_len = 0;
    ASSERT_EQ_INT(sh_persister_load_lobby_head(p, &head_json, &head_len), SH_PERSIST_OK, "load lobby head");
    ASSERT_STREQ(head_json, "{\"v\":1,\"kind\":\"cluster\",\"savedAt\":1700000000123}", "exact lobby head JSON");
    sh_persist_free(head_json);

    /* 2. Sessions hash */
    const char *s1 = "{\"id\":\"p1\",\"name\":\"Alice\",\"room\":\"ABCD\"}";
    const char *s2 = "{\"id\":\"p2\",\"name\":\"Bob\",\"room\":\"ABCD\"}";
    ASSERT_EQ_INT(sh_persister_save_session(p, "p1", s1, strlen(s1)), SH_PERSIST_OK, "save session p1");
    ASSERT_EQ_INT(sh_persister_save_session(p, "p2", s2, strlen(s2)), SH_PERSIST_OK, "save session p2");
    ASSERT_TRUE(mock_inspect_key(&srv, 3, "sp:lobby:sessions", &is_hash, &ttl), "exact key sp:lobby:sessions");
    ASSERT_TRUE(is_hash, "sp:lobby:sessions is hash");
    ASSERT_EQ_INT(ttl, SH_PERSIST_TTL_MS, "sp:lobby:sessions PEXPIRE == 25h");

    ShPersistKv *sessions = NULL;
    size_t scnt = 0;
    ASSERT_EQ_INT(sh_persister_load_all_sessions(p, &sessions, &scnt), SH_PERSIST_OK, "load_all_sessions");
    ASSERT_EQ_INT(scnt, 2, "loaded 2 sessions");
    const ShPersistKv *kv1 = find_kv(sessions, scnt, "p1");
    const ShPersistKv *kv2 = find_kv(sessions, scnt, "p2");
    ASSERT_TRUE(kv1 != NULL && strcmp((const char *)kv1->val, s1) == 0, "session p1 match");
    ASSERT_TRUE(kv2 != NULL && strcmp((const char *)kv2->val, s2) == 0, "session p2 match");
    sh_persist_kv_list_free(sessions, scnt);

    ASSERT_EQ_INT(sh_persister_del_session(p, "p1"), SH_PERSIST_OK, "del session p1");
    ASSERT_EQ_INT(sh_persister_load_all_sessions(p, &sessions, &scnt), SH_PERSIST_OK, "load sessions after del");
    ASSERT_EQ_INT(scnt, 1, "1 session remaining");
    ASSERT_TRUE(find_kv(sessions, scnt, "p1") == NULL && find_kv(sessions, scnt, "p2") != NULL, "only p2 remains");
    sh_persist_kv_list_free(sessions, scnt);

    /* 3. Rooms hash */
    const char *r1 = "{\"code\":\"ABCD\",\"host\":\"p2\",\"players\":[\"p2\"]}";
    const char *r2 = "{\"code\":\"WXYZ\",\"host\":\"p3\",\"players\":[\"p3\"]}";
    ASSERT_EQ_INT(sh_persister_save_room(p, "ABCD", r1, strlen(r1)), SH_PERSIST_OK, "save room ABCD");
    ASSERT_EQ_INT(sh_persister_save_room(p, "WXYZ", r2, strlen(r2)), SH_PERSIST_OK, "save room WXYZ");
    ASSERT_TRUE(mock_inspect_key(&srv, 3, "sp:lobby:rooms", &is_hash, &ttl), "exact key sp:lobby:rooms");
    ASSERT_TRUE(is_hash, "sp:lobby:rooms is hash");
    ASSERT_EQ_INT(ttl, SH_PERSIST_TTL_MS, "sp:lobby:rooms PEXPIRE == 25h");

    ShPersistKv *rooms = NULL;
    size_t rcnt = 0;
    ASSERT_EQ_INT(sh_persister_load_all_rooms(p, &rooms, &rcnt), SH_PERSIST_OK, "load_all_rooms");
    ASSERT_EQ_INT(rcnt, 2, "loaded 2 rooms");
    const ShPersistKv *rk1 = find_kv(rooms, rcnt, "ABCD");
    ASSERT_TRUE(rk1 != NULL && strcmp((const char *)rk1->val, r1) == 0, "room ABCD match");
    sh_persist_kv_list_free(rooms, rcnt);

    ASSERT_EQ_INT(sh_persister_del_room(p, "WXYZ"), SH_PERSIST_OK, "del room WXYZ");
    ASSERT_EQ_INT(sh_persister_load_all_rooms(p, &rooms, &rcnt), SH_PERSIST_OK, "load rooms after del");
    ASSERT_EQ_INT(rcnt, 1, "1 room remaining");
    sh_persist_kv_list_free(rooms, rcnt);

    /* 4. Match checkpoints (binary with NUL bytes + JSON) */
    uint8_t cp_bin[4096];
    for (size_t i = 0; i < sizeof(cp_bin); i++) cp_bin[i] = (uint8_t)((i * 13u) & 0xFFu);
    cp_bin[0] = 'S'; cp_bin[1] = 'H'; cp_bin[2] = 0x00; cp_bin[3] = 0x01;

    ASSERT_EQ_INT(sh_persister_save_checkpoint(p, "m-001", cp_bin, sizeof(cp_bin)),
                  SH_PERSIST_OK, "save binary checkpoint m-001");
    ASSERT_TRUE(mock_inspect_key(&srv, 3, "sp:cp:m-001", &is_hash, &ttl), "exact key sp:cp:m-001");
    ASSERT_TRUE(!is_hash, "sp:cp:m-001 is string key");
    ASSERT_EQ_INT(ttl, SH_PERSIST_TTL_MS, "sp:cp:m-001 TTL == 25h");

    uint8_t *cp_loaded = NULL;
    size_t cp_len = 0;
    ASSERT_EQ_INT(sh_persister_load_checkpoint(p, "m-001", &cp_loaded, &cp_len),
                  SH_PERSIST_OK, "load checkpoint m-001");
    ASSERT_EQ_INT(cp_len, sizeof(cp_bin), "checkpoint len exact");
    ASSERT_TRUE(memcmp(cp_loaded, cp_bin, sizeof(cp_bin)) == 0, "checkpoint bytes exact");
    sh_persist_free(cp_loaded);

    ASSERT_EQ_INT(sh_persister_del_checkpoint(p, "m-001"), SH_PERSIST_OK, "del checkpoint m-001");
    ASSERT_EQ_INT(sh_persister_load_checkpoint(p, "m-001", &cp_loaded, &cp_len),
                  SH_PERSIST_ERR_NOT_FOUND, "load deleted checkpoint -> NOT_FOUND");

    /* Oversize checkpoint rejected cleanly */
    ASSERT_EQ_INT(sh_persister_save_checkpoint(p, "huge", cp_bin, SH_PERSIST_MAX_CHECKPOINT_BYTES + 1u),
                  SH_PERSIST_ERR_TOO_LARGE, "reject >64MiB checkpoint");

    sh_persister_destroy(p);
    mock_server_stop(&srv);
}

/* =========================================================================
 * Test 5: ShPersister Atomic Local Disk Fallback & Dual-Mode Failover
 * ========================================================================= */

static bool dir_has_tmp_files(const char *dir_path) {
    DIR *d = opendir(dir_path);
    if (!d) return false;
    bool found = false;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strstr(de->d_name, ".tmp.") != NULL) {
            found = true;
            break;
        }
    }
    closedir(d);
    return found;
}

static void test_persister_disk_and_failover(void) {
    char tmpl[] = "/tmp/sh_persist_test_XXXXXX";
    char *dir = mkdtemp(tmpl);
    ASSERT_TRUE(dir != NULL, "mkdtemp for atomic disk test");
    if (!dir) return;

    ShPersisterConfig cfg;
    sh_persister_config_default(&cfg);
    cfg.disk_dir = dir;

    ShPersister *p = sh_persister_create(&cfg);
    ASSERT_TRUE(p != NULL, "sh_persister_create disk");
    ASSERT_EQ_INT(sh_persister_backend(p), SH_PERSIST_BACKEND_DISK, "active backend is DISK");
    ASSERT_EQ_INT(sh_persister_ping(p), SH_PERSIST_OK, "disk ping ok");

    /* 1. Lobby head save + atomic overwrite + load */
    ASSERT_EQ_INT(sh_persister_save_lobby_head(p, "local", INT64_C(1700000111222)),
                  SH_PERSIST_OK, "disk save lobby head");
    ASSERT_EQ_INT(sh_persister_save_lobby_head(p, "cluster", INT64_C(1700000999888)),
                  SH_PERSIST_OK, "disk overwrite lobby head");
    char *head = NULL;
    size_t hlen = 0;
    ASSERT_EQ_INT(sh_persister_load_lobby_head(p, &head, &hlen), SH_PERSIST_OK, "disk load lobby head");
    ASSERT_STREQ(head, "{\"v\":1,\"kind\":\"cluster\",\"savedAt\":1700000999888}", "disk lobby head JSON exact");
    sh_persist_free(head);

    /* 2. Sessions with special characters (safe bijective filename encoding) */
    const char *pid_special = "user:42/../evil%name";
    const char *s1 = "{\"id\":\"user:42/../evil%name\",\"ok\":true}";
    const char *s2 = "{\"id\":\"p_normal\",\"ok\":true}";
    ASSERT_EQ_INT(sh_persister_save_session(p, pid_special, s1, strlen(s1)), SH_PERSIST_OK, "disk save special session");
    ASSERT_EQ_INT(sh_persister_save_session(p, "p_normal", s2, strlen(s2)), SH_PERSIST_OK, "disk save normal session");

    /* Plant a simulated crashed .tmp file in sessions/ and verify loader ignores it */
    char stray[1024];
    snprintf(stray, sizeof(stray), "%s/sessions/crashed.json.tmp.99999", dir);
    int sfd = open(stray, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (sfd >= 0) {
        ssize_t wr = write(sfd, "{corrupt", 8);
        ASSERT_EQ_INT(wr, 8, "write simulated crash tmp file");
        close(sfd);
    }

    ShPersistKv *sessions = NULL;
    size_t scnt = 0;
    ASSERT_EQ_INT(sh_persister_load_all_sessions(p, &sessions, &scnt), SH_PERSIST_OK, "disk load_all_sessions");
    ASSERT_EQ_INT(scnt, 2, "disk loaded 2 sessions (ignored .tmp crash file)");
    const ShPersistKv *sk1 = find_kv(sessions, scnt, pid_special);
    const ShPersistKv *sk2 = find_kv(sessions, scnt, "p_normal");
    ASSERT_TRUE(sk1 != NULL && strcmp((const char *)sk1->val, s1) == 0, "special session key+val round-trip");
    ASSERT_TRUE(sk2 != NULL && strcmp((const char *)sk2->val, s2) == 0, "normal session round-trip");
    sh_persist_kv_list_free(sessions, scnt);

    (void)unlink(stray);

    ASSERT_EQ_INT(sh_persister_del_session(p, pid_special), SH_PERSIST_OK, "disk del special session");
    ASSERT_EQ_INT(sh_persister_del_session(p, pid_special), SH_PERSIST_OK, "disk del idempotent");
    ASSERT_EQ_INT(sh_persister_load_all_sessions(p, &sessions, &scnt), SH_PERSIST_OK, "disk reload sessions");
    ASSERT_EQ_INT(scnt, 1, "disk 1 session left");
    sh_persist_kv_list_free(sessions, scnt);

    /* 3. Rooms */
    const char *r1 = "{\"code\":\"RM01\",\"wave\":5}";
    ASSERT_EQ_INT(sh_persister_save_room(p, "RM01", r1, strlen(r1)), SH_PERSIST_OK, "disk save room RM01");
    ShPersistKv *rooms = NULL;
    size_t rcnt = 0;
    ASSERT_EQ_INT(sh_persister_load_all_rooms(p, &rooms, &rcnt), SH_PERSIST_OK, "disk load_all_rooms");
    ASSERT_EQ_INT(rcnt, 1, "disk 1 room");
    ASSERT_TRUE(find_kv(rooms, rcnt, "RM01") != NULL, "disk room RM01 present");
    sh_persist_kv_list_free(rooms, rcnt);
    ASSERT_EQ_INT(sh_persister_del_room(p, "RM01"), SH_PERSIST_OK, "disk del room RM01");

    /* 4. Binary checkpoint (256 KiB with NUL bytes) + atomic overwrite + delete */
    const size_t cp_sz = 256u * 1024u;
    uint8_t *cp_data = (uint8_t *)malloc(cp_sz);
    for (size_t i = 0; i < cp_sz; i++) cp_data[i] = (uint8_t)((i * 17u) ^ 0x5Au);
    cp_data[0] = 0x00;
    cp_data[cp_sz - 1u] = 0x00;

    ASSERT_EQ_INT(sh_persister_save_checkpoint(p, "cp-alpha", cp_data, cp_sz),
                  SH_PERSIST_OK, "disk save 256KiB binary cp");
    uint8_t *cp_out = NULL;
    size_t cp_out_len = 0;
    ASSERT_EQ_INT(sh_persister_load_checkpoint(p, "cp-alpha", &cp_out, &cp_out_len),
                  SH_PERSIST_OK, "disk load 256KiB binary cp");
    ASSERT_EQ_INT(cp_out_len, cp_sz, "disk cp length match");
    ASSERT_TRUE(memcmp(cp_out, cp_data, cp_sz) == 0, "disk cp byte-exact match");
    sh_persist_free(cp_out);

    /* Ensure zero leftover .tmp files in all subdirs */
    char sub_sessions[1024], sub_rooms[1024], sub_cp[1024];
    snprintf(sub_sessions, sizeof(sub_sessions), "%s/sessions", dir);
    snprintf(sub_rooms, sizeof(sub_rooms), "%s/rooms", dir);
    snprintf(sub_cp, sizeof(sub_cp), "%s/cp", dir);
    ASSERT_TRUE(!dir_has_tmp_files(dir), "no leftover .tmp in root");
    ASSERT_TRUE(!dir_has_tmp_files(sub_sessions), "no leftover .tmp in sessions/");
    ASSERT_TRUE(!dir_has_tmp_files(sub_rooms), "no leftover .tmp in rooms/");
    ASSERT_TRUE(!dir_has_tmp_files(sub_cp), "no leftover .tmp in cp/");

    ASSERT_EQ_INT(sh_persister_del_checkpoint(p, "cp-alpha"), SH_PERSIST_OK, "disk del cp-alpha");
    ASSERT_EQ_INT(sh_persister_load_checkpoint(p, "cp-alpha", &cp_out, &cp_out_len),
                  SH_PERSIST_ERR_NOT_FOUND, "disk load deleted cp -> NOT_FOUND");

    free(cp_data);
    sh_persister_destroy(p);

    /* 5. Dual-backend automatic fallback when Redis is unreachable */
    /* Bind & immediately close a loopback socket to get a guaranteed-closed port */
    int tmp_fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sa.sin_port = 0;
    uint16_t closed_port = 1;
    if (tmp_fd >= 0) {
        if (bind(tmp_fd, (struct sockaddr *)&sa, sizeof(sa)) == 0) {
            socklen_t sl = sizeof(sa);
            if (getsockname(tmp_fd, (struct sockaddr *)&sa, &sl) == 0) {
                closed_port = ntohs(sa.sin_port);
            }
        }
        close(tmp_fd);
    }

    char bad_url[128];
    snprintf(bad_url, sizeof(bad_url), "redis://localhost:%u/0", (unsigned)closed_port);
    ShPersisterConfig dual_cfg;
    sh_persister_config_default(&dual_cfg);
    dual_cfg.redis_url = bad_url;
    dual_cfg.disk_dir = dir;
    dual_cfg.timeout_ms = 500;
    dual_cfg.fallback_to_disk = true;

    ShPersister *dual = sh_persister_create(&dual_cfg);
    ASSERT_TRUE(dual != NULL, "dual persister created even when Redis down");
    ASSERT_EQ_INT(sh_persister_backend(dual), SH_PERSIST_BACKEND_DISK, "fell back to DISK backend");
    ASSERT_EQ_INT(sh_persister_save_checkpoint(dual, "fallback-cp", "ok-disk", 7),
                  SH_PERSIST_OK, "dual fallback save checkpoint");
    ASSERT_EQ_INT(sh_persister_load_checkpoint(dual, "fallback-cp", &cp_out, &cp_out_len),
                  SH_PERSIST_OK, "dual fallback load checkpoint");
    ASSERT_STREQ((const char *)cp_out, "ok-disk", "dual fallback content match");
    sh_persist_free(cp_out);
    sh_persister_destroy(dual);

    /* Clean up /tmp directory completely */
    rm_rf_tmp(dir);
    struct stat st;
    ASSERT_TRUE(stat(dir, &st) != 0, "tmp test dir cleaned up");
}

/* =========================================================================
 * Main
 * ========================================================================= */

int main(void) {
    int fds_before = count_open_fds();

    test_url_parser();
    test_resp2_codec();
    test_redis_client_tcp();
    test_persister_redis_roundtrip();
    test_persister_disk_and_failover();

    int fds_after = count_open_fds();
    if (fds_before >= 0 && fds_after >= 0) {
        ASSERT_EQ_INT(fds_after, fds_before, "zero leaked file descriptors");
    }

    printf("test_persist: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
