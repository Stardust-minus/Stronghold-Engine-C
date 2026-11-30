# syntax=docker/dockerfile:1
# Multi-stage zero-Node.js production build for Stronghold-Engine-C (stronghold_server)
#
# Build (portable x86_64 SSE4.1 default; override SH_ISA=avx2 or avx512 on matching hosts):
#   docker build -f deploy/Dockerfile -t stronghold-server:latest .
#   docker build -f deploy/Dockerfile --build-arg SH_ISA=avx2 -t stronghold-server:avx2 .

# ---------------------------------------------------------------------------
# Stage 1: Pure C23/C17 Builder (zero Node.js)
# ---------------------------------------------------------------------------
FROM debian:bookworm-slim AS builder

ARG SH_ISA=sse41
ARG CC=gcc

RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        build-essential \
        ca-certificates \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY Makefile ./
COPY include ./include
COPY src ./src

# Build static core + standalone stronghold_server binary only (no Node.js required)
RUN make -j"$(nproc)" CC="${CC}" SH_ISA="${SH_ISA}" server \
    && strip --strip-unneeded build/stronghold_server

# ---------------------------------------------------------------------------
# Stage 2: Minimal Runtime (zlib1g for RFC 7692 permessage-deflate, ZERO Node.js)
# ---------------------------------------------------------------------------
FROM debian:bookworm-slim AS runtime

RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        ca-certificates \
        curl \
        zlib1g \
    && rm -rf /var/lib/apt/lists/* \
    && groupadd --system --gid 10001 stronghold \
    && useradd --system --uid 10001 --gid stronghold --home-dir /app --shell /usr/sbin/nologin stronghold \
    && mkdir -p /app /var/lib/stronghold /etc/stronghold /srv/stronghold \
    && chown -R stronghold:stronghold /app /var/lib/stronghold

COPY --from=builder --chown=root:root --chmod=0755 /src/build/stronghold_server /usr/local/bin/stronghold_server

USER stronghold
WORKDIR /app

ENV PORT=3000

EXPOSE 3000

# /metrics returns 200 OK across all roles (standalone, ingress, coordinator, game-node)
HEALTHCHECK --interval=10s --timeout=3s --start-period=5s --retries=3 \
    CMD curl -fsS "http://127.0.0.1:${PORT}/metrics" >/dev/null || exit 1

STOPSIGNAL SIGTERM

ENTRYPOINT ["/usr/local/bin/stronghold_server"]
CMD ["--host", "any", "--port", "3000", "--role", "standalone", "--repo", "/srv/stronghold"]
