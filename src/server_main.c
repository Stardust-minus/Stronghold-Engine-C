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

static void print_usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s [options]\n"
            "  --port <port>        TCP listen port (default: %u)\n"
            "  --host <addr>        Bind address or 'any' / 'localhost' (default: any)\n"
            "  --public <dir>       Static web assets directory (optional)\n"
            "  --data <dir>         GameData JSON directory (optional; built-in synthetic if omitted)\n"
            "  --max-conns <n>      Maximum concurrent sockets (default: %u)\n"
            "  --threads <n>        Worker pool threads hint (default: 1)\n"
            "  -h, --help           Show this help message\n",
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
        } else if (strcmp(arg, "--public") == 0 && i + 1 < argc) {
            cfg.public_dir = argv[++i];
        } else if (strcmp(arg, "--data") == 0 && i + 1 < argc) {
            cfg.data_dir = argv[++i];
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
        } else {
            fprintf(stderr, "Unknown or incomplete option: %s\n", arg);
            print_usage(argv[0]);
            return 2;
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
            "stronghold_server listening on port %u (max_conns=%u, threads=%u, data_loaded=%s, stages=%u, chess=%u%s%s)\n",
            (unsigned)sh_server_port(srv),
            (unsigned)cfg.max_conns,
            (unsigned)cfg.worker_threads,
            init_st.data_loaded ? "true" : "false",
            (unsigned)init_st.stages,
            (unsigned)init_st.chess,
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
