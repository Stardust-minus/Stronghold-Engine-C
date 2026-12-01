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
            "  --versions <all|csv>        Enabled official versions (env: SP_VERSIONS)\n"
            "  --version-default <id>      Default lobby version (env: SP_VERSION_DEFAULT)\n"
            "  --version-vote-ms <ms>      Version switch vote timeout ms (default: 60000)\n"
            "  --version-retry-ms <ms>     Cooldown after declined/expired version vote ms\n"
            "  --client <source|build>     Serve public/build/index.html for / (env: SP_CLIENT)\n"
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

    bool cli_ws_comp_set = false;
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
            cli_ws_comp_set = true;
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
        } else if (strcmp(arg, "--cluster-secret-file") == 0 && i + 1 < argc) {
            cfg.cluster_secret_file = argv[++i];
        } else if (strcmp(arg, "--coordinator-host") == 0 && i + 1 < argc) {
            cfg.coordinator_host = argv[++i];
        } else if (strcmp(arg, "--coordinator-port") == 0 && i + 1 < argc) {
            uint32_t v = 0;
            if (!parse_u32_arg(argv[++i], &v) || v == 0u || v > 65535u) {
                fprintf(stderr, "Invalid --coordinator-port value\n");
                return 2;
            }
            cfg.coordinator_port = (uint16_t)v;
        } else if (strcmp(arg, "--game-nodes") == 0 && i + 1 < argc) {
            cfg.game_nodes_csv = argv[++i];
        } else if (strcmp(arg, "--identity-key") == 0 && i + 1 < argc) {
            cfg.identity_secret = argv[++i];
        } else if (strcmp(arg, "--result-key") == 0 && i + 1 < argc) {
            cfg.result_secret = argv[++i];
        } else if (strcmp(arg, "--limit-file") == 0 && i + 1 < argc) {
            cfg.limit_file = argv[++i];
        } else if (strcmp(arg, "--redis-url") == 0 && i + 1 < argc) {
            cfg.redis_url = argv[++i];
        } else if (strcmp(arg, "--redis-password-file") == 0 && i + 1 < argc) {
            cfg.redis_password_file = argv[++i];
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
        } else if (strcmp(arg, "--versions") == 0 && i + 1 < argc) {
            cfg.versions_csv = argv[++i];
        } else if (strcmp(arg, "--version-default") == 0 && i + 1 < argc) {
            cfg.version_default = argv[++i];
        } else if (strcmp(arg, "--version-vote-ms") == 0 && i + 1 < argc) {
            uint32_t v = 0;
            if (parse_u32_arg(argv[++i], &v) && v >= 500u && v <= 600000u) cfg.version_vote_ms = (int64_t)v;
        } else if (strcmp(arg, "--version-retry-ms") == 0 && i + 1 < argc) {
            uint32_t v = 0;
            if (parse_u32_arg(argv[++i], &v) && v <= 600000u) cfg.version_retry_ms = (int64_t)v;
        } else if (strcmp(arg, "--client") == 0 && i + 1 < argc) {
            const char *cm = argv[++i];
            cfg.client_build_mode = (strcmp(cm, "build") == 0);
        } else if (strcmp(arg, "--packs-dir") == 0 && i + 1 < argc) {
            cfg.packs_dir = argv[++i];
        } else if (strcmp(arg, "--owner-file") == 0 && i + 1 < argc) {
            cfg.owner_file = argv[++i];
        } else if (strcmp(arg, "--identity-key-file") == 0 && i + 1 < argc) {
            cfg.identity_key_file = argv[++i];
        } else if (strcmp(arg, "--result-key-file") == 0 && i + 1 < argc) {
            cfg.result_key_file = argv[++i];
        } else if (strcmp(arg, "--rate-per-sec") == 0 && i + 1 < argc) {
            uint32_t v = 0;
            if (parse_u32_arg(argv[++i], &v) && v >= 1u && v <= 60000u) {
                if (!cfg.has_rate_limit_cfg) {
                    cfg.has_rate_limit_cfg = true;
                    cfg.rate_limit_cfg.rate_per_sec = (uint16_t)SH_NET_RATE_PER_SEC;
                    cfg.rate_limit_cfg.rate_burst = (uint16_t)SH_NET_RATE_BURST;
                    cfg.rate_limit_cfg.abuse_drops_per_sec = (uint16_t)SH_NET_ABUSE_DROPS_PER_SEC;
                    cfg.rate_limit_cfg.heavy_per_sec = (uint16_t)SH_NET_HEAVY_PER_SEC;
                    cfg.rate_limit_cfg.heavy_burst = (uint16_t)SH_NET_HEAVY_BURST;
                }
                cfg.rate_limit_cfg.rate_per_sec = (uint16_t)v;
            }
        } else if (strcmp(arg, "--rate-burst") == 0 && i + 1 < argc) {
            uint32_t v = 0;
            if (parse_u32_arg(argv[++i], &v) && v >= 1u && v <= 60000u) {
                if (!cfg.has_rate_limit_cfg) {
                    cfg.has_rate_limit_cfg = true;
                    cfg.rate_limit_cfg.rate_per_sec = (uint16_t)SH_NET_RATE_PER_SEC;
                    cfg.rate_limit_cfg.rate_burst = (uint16_t)SH_NET_RATE_BURST;
                    cfg.rate_limit_cfg.abuse_drops_per_sec = (uint16_t)SH_NET_ABUSE_DROPS_PER_SEC;
                    cfg.rate_limit_cfg.heavy_per_sec = (uint16_t)SH_NET_HEAVY_PER_SEC;
                    cfg.rate_limit_cfg.heavy_burst = (uint16_t)SH_NET_HEAVY_BURST;
                }
                cfg.rate_limit_cfg.rate_burst = (uint16_t)v;
            }
        } else if (strcmp(arg, "--heavy-per-sec") == 0 && i + 1 < argc) {
            uint32_t v = 0;
            if (parse_u32_arg(argv[++i], &v) && v >= 1u && v <= 60000u) {
                if (!cfg.has_rate_limit_cfg) {
                    cfg.has_rate_limit_cfg = true;
                    cfg.rate_limit_cfg.rate_per_sec = (uint16_t)SH_NET_RATE_PER_SEC;
                    cfg.rate_limit_cfg.rate_burst = (uint16_t)SH_NET_RATE_BURST;
                    cfg.rate_limit_cfg.abuse_drops_per_sec = (uint16_t)SH_NET_ABUSE_DROPS_PER_SEC;
                    cfg.rate_limit_cfg.heavy_per_sec = (uint16_t)SH_NET_HEAVY_PER_SEC;
                    cfg.rate_limit_cfg.heavy_burst = (uint16_t)SH_NET_HEAVY_BURST;
                }
                cfg.rate_limit_cfg.heavy_per_sec = (uint16_t)v;
            }
        } else if (strcmp(arg, "--heavy-burst") == 0 && i + 1 < argc) {
            uint32_t v = 0;
            if (parse_u32_arg(argv[++i], &v) && v >= 1u && v <= 60000u) {
                if (!cfg.has_rate_limit_cfg) {
                    cfg.has_rate_limit_cfg = true;
                    cfg.rate_limit_cfg.rate_per_sec = (uint16_t)SH_NET_RATE_PER_SEC;
                    cfg.rate_limit_cfg.rate_burst = (uint16_t)SH_NET_RATE_BURST;
                    cfg.rate_limit_cfg.abuse_drops_per_sec = (uint16_t)SH_NET_ABUSE_DROPS_PER_SEC;
                    cfg.rate_limit_cfg.heavy_per_sec = (uint16_t)SH_NET_HEAVY_PER_SEC;
                    cfg.rate_limit_cfg.heavy_burst = (uint16_t)SH_NET_HEAVY_BURST;
                }
                cfg.rate_limit_cfg.heavy_burst = (uint16_t)v;
            }
        } else if (strcmp(arg, "--timer-scale") == 0 && i + 1 < argc) {
            double ts = strtod(argv[++i], NULL);
            if (ts > 0.0 && ts <= 10.0) cfg.timer_scale = ts;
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
    if (!cfg.cluster_secret_file) {
        const char *env = getenv("ARK_CLUSTER_SECRET_FILE");
        if (env && env[0]) cfg.cluster_secret_file = env;
    }
    if (!cfg.coordinator_host) {
        const char *env = getenv("ARK_COORDINATOR_HOST");
        if (env && env[0]) cfg.coordinator_host = env;
    }
    if (cfg.coordinator_port == 0u) {
        const char *env = getenv("ARK_COORDINATOR_PORT");
        uint32_t v = 0;
        if (env && env[0] && parse_u32_arg(env, &v) && v > 0u && v <= 65535u) {
            cfg.coordinator_port = (uint16_t)v;
        }
    }
    if (!cfg.game_nodes_csv) {
        const char *env = getenv("ARK_GAME_NODES");
        if (env && env[0]) cfg.game_nodes_csv = env;
    }
    if (!cfg.identity_secret) {
        const char *env = getenv("ARK_IDENTITY_SECRET");
        if (env && env[0]) cfg.identity_secret = env;
    }
    if (!cfg.result_secret) {
        const char *env = getenv("ARK_RESULT_SECRET");
        if (env && env[0]) cfg.result_secret = env;
    }
    if (!cfg.identity_key_file) {
        const char *env = getenv("SP_IDENTITY_KEY_FILE");
        if (env && env[0]) cfg.identity_key_file = env;
    }
    if (!cfg.result_key_file) {
        const char *env = getenv("SP_RESULT_KEY_FILE");
        if (env && env[0]) cfg.result_key_file = env;
    }
    if (!cfg.owner_file) {
        const char *env = getenv("SP_OWNER_FILE");
        if (env && env[0]) cfg.owner_file = env;
    }
    if (!cfg.limit_file) {
        const char *env = getenv("ARK_ONLINE_LIMIT_FILE");
        if (!env || !env[0]) env = getenv("SP_ONLINE_LIMIT_FILE");
        if (env && env[0]) cfg.limit_file = env;
    }
    if (!cfg.redis_url) {
        const char *env = getenv("REDIS_URL");
        if (!env || !env[0]) env = getenv("SP_REDIS_URL");
        if (env && env[0]) cfg.redis_url = env;
    }
    if (!cfg.redis_password_file) {
        const char *env = getenv("SP_REDIS_PASSWORD_FILE");
        if (env && env[0]) cfg.redis_password_file = env;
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
    if (!cfg.versions_csv) {
        const char *env = getenv("SP_VERSIONS");
        if (env && env[0]) cfg.versions_csv = env;
    }
    if (!cfg.version_default) {
        const char *env = getenv("SP_VERSION_DEFAULT");
        if (env && env[0]) cfg.version_default = env;
    }
    if (!cli_ws_comp_set) {
        const char *env = getenv("SP_WS_COMPRESSION");
        if (env && env[0]) {
            bool wsc = false;
            if (parse_onoff_arg(env, &wsc)) cfg.ws_compression = wsc;
        }
    }
    if (!cfg.client_build_mode) {
        const char *env = getenv("SP_CLIENT");
        if (env && strcmp(env, "build") == 0) cfg.client_build_mode = true;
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
