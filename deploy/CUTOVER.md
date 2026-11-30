# Zero-Downtime Blue-Green Cutover & Instant Rollback Runbook

This runbook covers migrating live traffic from the legacy Node.js backend (**Blue**) to the pure-C23 `stronghold_server` backend (**Green**) with zero downtime and sub-5-second rollback.

---

## 1. Pre-Flight Checklist

Verify all items on the **Green** stack before shifting any production traffic:

1. **Binary & runtime libraries**:
   - Confirm `stronghold_server` starts cleanly and `libz.so.1` (`zlib1g`) is present for RFC 7692 `permessage-deflate`:
     ```bash
     ldconfig -p | grep libz.so.1
     /usr/local/bin/stronghold_server --help
     ```
2. **Secret & keyring parity** (Blue and Green MUST share identical secrets so active cookies, match receipts, and cluster tickets validate seamlessly across both stacks):
   - `ARK_CLUSTER_SECRET` (>= 32 bytes; shared across `ingress`, `coordinator`, `game-node-*`)
   - `ARK_IDENTITY_SECRET` (identical `id1.*` keyring)
   - `ARK_RESULT_SECRET` (identical `rc1.*` keyring)
3. **Static assets, GameData, and OnlineLimit file**:
   - Verify `SP_REPO_DIR` contains `public/`, `data/`, `shared/`, and `server/sim/`.
   - Confirm `onlineLimit.json` is readable by user `stronghold` and has valid flat JSON (e.g., `{"limit":5000,"maintenance":0}`).
4. **Redis & disk fallback**:
   - Verify Redis reachability (`redis-cli -u "$REDIS_URL" ping` returns `PONG`) and `/var/lib/stronghold` is writable by `stronghold`.
5. **OS socket tuning**:
   - `LimitNOFILE=1048576` active (`cat /proc/$(pidof stronghold_server)/limits | grep "open files"`).
   - Kernel backlog headroom: `net.core.somaxconn >= 65535`, `net.ipv4.tcp_max_syn_backlog >= 65535`.
6. **Health & metrics smoke check on Green**:
   ```bash
   # Standalone / Coordinator:
   curl -fsS http://127.0.0.1:3100/healthz
   # All roles (standalone / ingress / coordinator / game-node):
   curl -fsS http://127.0.0.1:3100/metrics
   ```
   Confirm `"ok":true`, `"data_loaded":true`, `"stages" > 0`, and `"chess" > 0`.

---

## 2. Blue-Green Topology & Canary Traffic Split

Run **Blue** (legacy Node.js) on port `3000` and **Green** (`stronghold_server`) on port `3100` behind your edge reverse proxy (Nginx / HAProxy / Envoy). WebSocket upgrades (`/ws`) are stateful per connection, so existing Blue matches stay pinned to Blue while new sessions split by weight.

Example Nginx upstream configuration:

```nginx
upstream stronghold_edge {
    server 127.0.0.1:3000 weight=95;  # Blue (legacy Node.js)
    server 127.0.0.1:3100 weight=5;   # Green (stronghold_server C23)
}
```

### Progressive Canary Ramp

| Stage | Blue Weight | Green Weight | Hold Window | Gate Criteria |
| --- | ---: | ---: | --- | --- |
| 0. Shadow / Smoke | 100 | 0 | 5 min | Synthetic WS match + `/healthz` + `/metrics` green |
| 1. Canary 5% | 95 | 5 | 15 min | Zero 5xx, zero `abuse_closes` spike, normal `dropped_snaps` |
| 2. Ramp 25% | 75 | 25 | 20 min | Stable `rss_kb`, match completion receipts valid (`rc1.*`) |
| 3. Ramp 50% | 50 | 50 | 30 min | Latency P99 <= Blue, zero `backpressure_closes` |
| 4. Cutover 100% | 0 | 100 | 24 hr | Keep Blue warm in standby for instant rollback |

Reload proxy cleanly at each step without dropping live WebSockets (`nginx -t && nginx -s reload`).

---

## 3. Metrics & SLO Thresholds to Watch

Poll `GET /metrics` every 5-10 seconds on each Green node and monitor:

| Metric Key | Expected Healthy Range | Action if Breached |
| --- | --- | --- |
| `data_loaded` | `true` (`stages > 0`, `chess > 0`) | Abort cutover immediately; inspect `--repo` / `--data` path |
| `activeConns` / `wsConns` | Tracks expected canary share | Check proxy routing / `LimitNOFILE` |
| `active_matches` | Balanced across `game-node-*` | Verify `ShClusterRouter` health probes |
| `dropped_snaps` | Near 0 (only slow clients) | Inspect client bandwidth / `ws_compression` |
| `backpressure_closes` | 0 (or < 0.1% of sessions) | Check outbound NIC saturation / `hard_buffer_bytes` |
| `heartbeat_closes` | Baseline only | Check proxy `proxy_read_timeout` >= 60s |
| `rate_drops` / `abuse_closes` | Baseline only | Verify proxy forwards real client traffic normally |
| `rss_kb` | Flat / linear with `active_matches` | Watch for unexpected growth over 30-min soak |
| `uptime_ms` | Monotonically increasing | Any reset indicates crash/restart -> rollback immediately |

---

## 4. Graceful Drain of Blue (Post-100% Cutover)

Once Green serves 100% of new traffic and holds steady:

1. Set maintenance mode on Blue's `onlineLimit.json` (`{"maintenance":1}`) so Blue refuses new joins while existing matches finish cleanly.
2. Wait until Blue reports `active_matches == 0` and `wsConns == 0` (or desired drain window expires).
3. Stop Blue cleanly (`SIGTERM`); keep its unit/container image available for 24 hours before decommissioning.

---

## 5. Instant Rollback (< 5 Seconds)

If any SLO regresses during canary or cutover:

### Option A: Reverse Proxy Instant Flip (Recommended)
1. Restore upstream weights to **Blue=100, Green=0** (comment out Green `server 127.0.0.1:3100`).
2. Reload proxy:
   ```bash
   nginx -t && nginx -s reload
   ```
3. All new HTTP/WS traffic returns to Blue within 1 second. Active Green matches either finish naturally or reconnect seamlessly to Blue using the shared `ARK_IDENTITY_SECRET` / `ARK_RESULT_SECRET` keyrings and Redis state.

### Option B: Direct Host Cutover (systemd)
```bash
sudo systemctl stop stronghold-c.service
sudo systemctl start stronghold-js.service
```

### Post-Rollback Diagnostics
Before retrying cutover, capture:
- `curl -s http://127.0.0.1:3100/metrics` snapshot
- `journalctl -u stronghold-c.service --since "30 minutes ago" --no-pager`
- Docker cluster logs if running multi-role Compose:
  `docker compose -f deploy/docker-compose.cluster.yml logs --tail=500`
