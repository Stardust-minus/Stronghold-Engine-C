#define _GNU_SOURCE

#include "stronghold/sh_server.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static ShServer *volatile g_server = NULL;

static void on_shutdown_signal(int sig) {
    (void)sig;
    ShServer *srv = g_server;
    if (srv) {
        sh_server_stop(srv);
    }
}

static const char *role_to_str(ShServerRole r) {
    switch (r) {
        case SH_ROLE_STANDALONE:  return "standalone";
        case SH_ROLE_INGRESS:     return "ingress";
        case SH_ROLE_COORDINATOR: return "coordinator";
        case SH_ROLE_GAME_NODE:   return "game-node";
        default:                  return "standalone";
    }
}

static bool parse_role_arg(const char *s, ShServerRole *out) {
    if (!s || !s[0]) return false;
    if (strcmp(s, "standalone") == 0)  { *out = SH_ROLE_STANDALONE;  return true; }
    if (strcmp(s, "ingress") == 0)     { *out = SH_ROLE_INGRESS;     return true; }
    if (strcmp(s, "coordinator") == 0) { *out = SH_ROLE_COORDINATOR; return true; }
    if (strcmp(s, "game-node") == 0 || strcmp(s, "gamenode") == 0) {
        *out = SH_ROLE_GAME_NODE;
        return true;
    }
    return false;
}

static bool parse_onoff_arg(const char *s, bool *out) {
    if (!s || !s[0]) return false;
    if (strcmp(s, "on") == 0 || strcmp(s, "true") == 0 || strcmp(s, "1") == 0) {
        *out = true;
        return true;
    }
    if (strcmp(s, "off") == 0 || strcmp(s, "false") == 0 || strcmp(s, "0") == 0) {
        *out = false;
        return true;
    }
    return false;
}

static void print_usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s [options]\n"
            "  --port <port>               TCP listen port (default: %u)\n"
            "  --host <addr>               Bind address or 'any' / 'localhost' (default: any)\n"
            "  --repo <dir>                Repo root containing public/, data/, shared/, server/sim/\n"
            "  --public <dir>              Static web assets directory (optional)\n"
            "  --data <dir>                GameData JSON directory (optional; built-in synthetic if omitted)\n"
            "  --ws-compression <on|off>   Enable RFC 7692 permessage-deflate (default: on)\n"
            "  --role <role>               standalone | ingress | coordinator | game-node (default: standalone)\n"
            "  --node-id <id>              Cluster node identifier (default: node-1; env: ARK_NODE_ID)\n"
            "  --build-tag <tag>           Client build tag for /client-build & /healthz (env: SP_CLIENT_BUILD)\n"
            "  --cluster-secret <str>      Cluster HMAC secret (env: ARK_CLUSTER_SECRET)\n"
            "  --identity-key <str>        Identity signing key/keyring (env: ARK_IDENTITY_SECRET)\n"
            "  --result-key <str>          Match receipt signing key/keyring (env: ARK_RESULT_SECRET)\n"
            "  --limit-file <path>         OnlineLimit hot-reload JSON file (env: ARK_ONLINE_LIMIT_FILE)\n"
            "  --redis-url <url>           Redis/Valkey URL (env: REDIS_URL)\n"
            "  --disk-persist <dir>        Atomic local disk persistence directory (env: ARK_PERSIST_DIR)\n"
            "  --allow-healthz-all <on|off> Allow /healthz on ingress/game-node roles (default: off)\n"
            "  --max-conns <n>             Maximum concurrent sockets (default: %u)\n"
            "  --threads <n>               Worker pool threads hint (default: 1)\n"
            "  -h, --help                  Show this help message\n",
            prog, SH_SERVER_DEFAULT_PORT, SH_SERVER_DEFAULT_MAX_CONNS);
}

static bool parse_u32_arg(const char *s, uint32_t *out) {
    if (!s || !s[0]) return false;
    char *end = NULL;
    errno = 0;
    unsigned long v = strtoul(s, &end, 10);
    if (errno != 0 || !end || *end != '\0' || v > UINT32_MAX) return false;
    *out = (uint32_t)v;
    return true;
}

int main(int argc, char **argv) {
    ShServerConfig cfg;
    sh_server_config_default(&cfg);
    cfg.worker_threads = 1u;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (strcmp(arg, "--port") == 0 && i + 1 < argc) {
            uint32_t v = 0;
            if (!parse_u32_arg(argv[++i], &v) || v > 65535u) {
                fprintf(stderr, "Invalid --port value\n");
                return 2;
            }
            cfg.port = (uint16_t)v;
        } else if (strcmp(arg, "--host") == 0 && i + 1 < argc) {
            cfg.bind_host = argv[++i];
        } else if (strcmp(arg, "--repo") == 0 && i + 1 < argc) {
            cfg.repo_dir = argv[++i];
        } else if (strcmp(arg, "--public") == 0 && i + 1 < argc) {
            cfg.public_dir = argv[++i];
        } else if (strcmp(arg, "--data") == 0 && i + 1 < argc) {
            cfg.data_dir = argv[++i];
        } else if (strcmp(arg, "--ws-compression") == 0 && i + 1 < argc) {
            if (!parse_onoff_arg(argv[++i], &cfg.ws_compression)) {
                fprintf(stderr, "Invalid --ws-compression value (expected on|off)\n");
                return 2;
            }
        } else if (strcmp(arg, "--role") == 0 && i + 1 < argc) {
            if (!parse_role_arg(argv[++i], &cfg.role)) {
                fprintf(stderr, "Invalid --role value (expected standalone|ingress|coordinator|game-node)\n");
                return 2;
            }
        } else if (strcmp(arg, "--node-id") == 0 && i + 1 < argc) {
            cfg.node_id = argv[++i];
        } else if (strcmp(arg, "--build-tag") == 0 && i + 1 < argc) {
            cfg.build_tag = argv[++i];
        } else if (strcmp(arg, "--cluster-secret") == 0 && i + 1 < argc) {
            cfg.cluster_secret = argv[++i];
        } else if (strcmp(arg, "--identity-key") == 0 && i + 1 < argc) {
            cfg.identity_secret = argv[++i];
        } else if (strcmp(arg, "--result-key") == 0 && i + 1 < argc) {
            cfg.result_secret = argv[++i];
        } else if (strcmp(arg, "--limit-file") == 0 && i + 1 < argc) {
            cfg.limit_file = argv[++i];
        } else if (strcmp(arg, "--redis-url") == 0 && i + 1 < argc) {
            cfg.redis_url = argv[++i];
        } else if (strcmp(arg, "--disk-persist") == 0 && i + 1 < argc) {
            cfg.disk_persist_dir = argv[++i];
        } else if (strcmp(arg, "--allow-healthz-all") == 0 && i + 1 < argc) {
            if (!parse_onoff_arg(argv[++i], &cfg.allow_healthz_on_all_roles)) {
                fprintf(stderr, "Invalid --allow-healthz-all value (expected on|off)\n");
                return 2;
            }
        } else if (strcmp(arg, "--max-conns") == 0 && i + 1 < argc) {
            uint32_t v = 0;
            if (!parse_u32_arg(argv[++i], &v) || v == 0u || v > 1000000u) {
                fprintf(stderr, "Invalid --max-conns value\n");
                return 2;
            }
            cfg.max_conns = v;
        } else if (strcmp(arg, "--threads") == 0 && i + 1 < argc) {
            uint32_t v = 0;
            if (!parse_u32_arg(argv[++i], &v) || v == 0u || v > 256u) {
                fprintf(stderr, "Invalid --threads value\n");
                return 2;
            }
            cfg.worker_threads = v;
        } else if (strcmp(arg, "--max-spectators") == 0 && i + 1 < argc) {
            uint32_t v = 0;
            if (parse_u32_arg(argv[++i], &v) && v >= 1u && v <= SH_LOBBY_SPECTATORS_CAP) {
                cfg.has_lobby_caps = true;
                cfg.lobby_caps.max_spectators = (uint8_t)v;
            } else {
                fprintf(stderr, "Warning: --max-spectators ignored (expected integer 1..%u; keeping default %u)\n",
                        (unsigned)SH_LOBBY_SPECTATORS_CAP, (unsigned)SH_LOBBY_DEFAULT_MAX_SPECTATORS);
            }
        } else {
            fprintf(stderr, "Unknown or incomplete option: %s\n", arg);
            print_usage(argv[0]);
            return 2;
        }
    }

    /* Fall back to environment variables when CLI flags are omitted */
    if (!cfg.cluster_secret) {
        const char *env = getenv("ARK_CLUSTER_SECRET");
        if (env && env[0]) cfg.cluster_secret = env;
    }
    if (!cfg.identity_secret) {
        const char *env = getenv("ARK_IDENTITY_SECRET");
        if (env && env[0]) cfg.identity_secret = env;
    }
    if (!cfg.result_secret) {
        const char *env = getenv("ARK_RESULT_SECRET");
        if (env && env[0]) cfg.result_secret = env;
    }
    if (!cfg.limit_file) {
        const char *env = getenv("ARK_ONLINE_LIMIT_FILE");
        if (env && env[0]) cfg.limit_file = env;
    }
    if (!cfg.redis_url) {
        const char *env = getenv("REDIS_URL");
        if (env && env[0]) cfg.redis_url = env;
    }
    if (!cfg.disk_persist_dir) {
        const char *env = getenv("ARK_PERSIST_DIR");
        if (env && env[0]) cfg.disk_persist_dir = env;
    }
    if (!cfg.node_id) {
        const char *env = getenv("ARK_NODE_ID");
        if (env && env[0]) cfg.node_id = env;
    }
    if (!cfg.build_tag) {
        const char *env = getenv("SP_CLIENT_BUILD");
        if (env && env[0]) cfg.build_tag = env;
    }
    if (!cfg.has_lobby_caps || cfg.lobby_caps.max_spectators == 0u) {
        const char *env = getenv("SP_MAX_SPECTATORS");
        if (env && env[0]) {
            uint32_t v = 0;
            if (parse_u32_arg(env, &v) && v >= 1u && v <= SH_LOBBY_SPECTATORS_CAP) {
                cfg.has_lobby_caps = true;
                cfg.lobby_caps.max_spectators = (uint8_t)v;
            } else {
                fprintf(stderr, "Warning: SP_MAX_SPECTATORS=%s ignored (expected integer 1..%u; keeping default %u)\n",
                        env, (unsigned)SH_LOBBY_SPECTATORS_CAP, (unsigned)SH_LOBBY_DEFAULT_MAX_SPECTATORS);
            }
        }
    }

    signal(SIGPIPE, SIG_IGN);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_shutdown_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    ShServer *srv = sh_server_create(&cfg);
    if (!srv) {
        fprintf(stderr, "Failed to initialize ShServer\n");
        return 1;
    }

    if (sh_server_listen(srv) != 0) {
        fprintf(stderr, "Failed to bind/listen on port %u: %s\n",
                (unsigned)cfg.port, strerror(errno));
        sh_server_destroy(srv);
        return 1;
    }

    g_server = srv;
    ShServerStats init_st;
    sh_server_get_stats(srv, &init_st);
    fprintf(stdout,
            "stronghold_server listening on port %u (role=%s, ws_compression=%s, max_conns=%u, threads=%u, data_loaded=%s, stages=%u, chess=%u%s%s%s%s)\n",
            (unsigned)sh_server_port(srv),
            role_to_str(cfg.role),
            cfg.ws_compression ? "on" : "off",
            (unsigned)cfg.max_conns,
            (unsigned)cfg.worker_threads,
            init_st.data_loaded ? "true" : "false",
            (unsigned)init_st.stages,
            (unsigned)init_st.chess,
            cfg.repo_dir ? ", repo=" : "",
            cfg.repo_dir ? cfg.repo_dir : "",
            cfg.public_dir ? ", public=" : "",
            cfg.public_dir ? cfg.public_dir : "");
    fflush(stdout);

    int rc = sh_server_run(srv);

    g_server = NULL;
    ShServerStats st;
    sh_server_get_stats(srv, &st);
    fprintf(stdout,
            "stronghold_server shutdown cleanly (accepted=%llu, rx_frames=%llu, tx_frames=%llu)\n",
            (unsigned long long)st.total_accepted,
            (unsigned long long)st.rx_frames,
            (unsigned long long)st.tx_frames);
    fflush(stdout);

    sh_server_destroy(srv);
    return (rc == 0) ? 0 : 1;
}
