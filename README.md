# Stronghold-Engine-C

Full-stack pure **C23** (auto-detects `-std=c23` / `-std=c2x` on GCC 13+/Clang 18+, fallback `-std=c17`) zero-dependency server, simulation, coop lobby, network packet stack, bot rehearsal, and RL compute engine for **Stronghold Protocol: Alliance (卫戍协议：盟约)**, targeting 100% bit-exact & wire-compatible parity with [`Stronghold-Protocol` (`c6f76bcd4`)](https://github.com/Stardust-minus/Stronghold-Protocol).

Designed to run in **four modes** from one unified pure-C23 codebase:
- **Standalone & Multi-Role Pure-C23 Server (`build/stronghold_server`)** — Zero-Node, zero-OpenSSL Linux `epoll` HTTP/WS server with RFC 7692 `permessage-deflate` (runtime `dlopen("libz.so.1")`), `sendfile` static serving, Coop Lobby / Exact Matchmaker / `stateDelta`, full 9-phase `ShLiveMatch` + real-browser `m.public`/`m.private`/`m.field`/`b.snap`/`b.ev`/`b.damage`/`m.result`/`m.receipt`, pure-C23 SHA-256/HMAC-SHA256 cluster auth (`standalone` / `ingress` / `coordinator` / `game-node`), 5 s `onlineLimit` hot-reload, `id1.*` identity cookies, `rc1.*` match receipts, and zero-dep Redis RESP2 + atomic disk CRC-32 checkpointing. Verified end-to-end with **real Google Chrome** (**0 JS exceptions**).
- **Plug-and-Play Node.js Native Addon (`build/stronghold_engine.node`)** — Zero-dependency N-API 8 bindings with `SP_ENGINE_BACKEND=js|c|diff|auto` switching across combat sim, wire streaming, AVX2 WebSocket/UTF-8/`stateDelta`, and Coop Lobby.
- **RL Training & Evaluation (`libstronghold.so` + Python `ctypes`/NumPy)** — Direct in-process zero-malloc C23 simulation (**>5.0M ticks/s** single-core, **129M ticks/s** 32-thread) and register-blocked **AVX2+FMA** RL neural kernels (**122.8 GFLOP/s** single-core).
- **Browser Client Local-Replica WebAssembly (`src/bindings/wasm/wasm_exports.c` + `js/wasm.js`)** — Compiles the exact same deterministic C23 combat core + wire emitter to freestanding WASM so browser clients run zero-GC local replicas bit-identical to the C server.

---

## Verified Parity & Benchmarks

### 1. Bit-Exact Determinism & Wire Parity vs `Stronghold-Protocol` (`c6f76bcd4`)
All simulation, match pool, bot, and wire translation units compile with `-ffp-contract=off -fno-fast-math` (strict IEEE-754 rounding, zero FMA contraction):
- **`detmath`** (`hypot`, `roundHalfEven`, `powi`, `sin`, `cos`, `atan2`): **22,314 / 22,314** bit-for-bit identical.
- **`rng`** (Mulberry32 + `deriveSeed`): **10,005 / 10,005** bit-for-bit identical.
- **`Grid`** (SPFA flow fields, preference smoothing, `waypoints`, `findPath`, `fieldLength`, `straightClear`, crate rerouting across all **13 official stages**): **466 / 466** identical.
- **End-to-End Battle Shadow Diff** (`stateHash` verified on **every tick**, 0 mismatches):
  - Single-lane 8-enemy: **747 / 747 ticks, 0 mismatches**.
  - Multi-row diagonal 24-enemy 4-ally: **1,253 / 1,253 ticks, 0 mismatches** (`finalHash = 4009613671`).
  - Heavy 4-lane 60-enemy 8-ally: **1,290 / 1,290 ticks, 0 mismatches** (`finalHash = 1282328617`).
- **Full Official `Stronghold-Protocol` Golden Corpus Replay (`GOLDEN_FULL=1 GOLDEN_ALL_MATCHES=1`, live C23 `detmath` + `Grid` SPFA adapters)**:
  - **`291 / 291` scenarios across all 6 families (`fields=22`, `standins=10`, `diy=143`, `bonds=46`, `roster=49`, `matches=21`): `diffs = 0`**!
  - **450 real `Match` `m.public`/`m.private` frames** via C23 `js/adapters/stateTransport.js` → official `StateReceiver`: **`diffs = 0`** (**87.3%** wire savings).
- **Full Pure-C23 + Cross-Language Test Suite (21/21 suites PASSED, ASan+UBSan+LSan clean)**:
  - `test_core` (sim, lazy CoW grid, `ShWaveTemplate`, route recycling, zero-malloc `sh_battle_reset`)
  - `test_hooks` (**9/9** — 47-event priority hook bus, `MAX_HOOK_DEPTH`, `(due, seq)` scheduler + `holdsBattle`, `reduction_group`, `loseHp`, `epResistance`, `APOPTOSIS`/`EROSION`/`NECROSIS`, `COLD→FREEZE`, `LEVITATE`, `applyStrongest`)
  - `test_mechanics` (**9/9** — exact `forceLevel`/`PUSH_TILES_EFFECT` displacement, 10-tile 90° fear fan & 5-step BFS, attract, `portalPickup`, all 6 stage tile terrains & destructible crates)
  - `test_skills` (**14/14** — `duration`/`ammo`/`charges`/`toggle`/`passive`/`instant`/`TAKE_DAMAGE`/`overdrive` skills + all 10 profession archetypes: boomerang, chain, medic modes, drone ramp, mystic, dollkeeper, musha/reaper, merchant, bard, fortress)
  - `test_data` (direct zero-dep `data/*.json` loader: **13 stages + 156 prewarmed SPFA flow fields, 38 waves, 249 enemies, 282 chess, 23 bonds, 115 items, 40 bands, 10 bosses, 22 tokens, 249 garrisons** loaded in **14.5 ms**, **7.55 MB** shared immutable RAM)
  - `test_content_core` (**15/15** — airflow/crate/turret/salt-cannon/mound stage devices, blackboard `genericKit`/`genericTalents`, zero-JS Plugin DSL VM with 8,000 budget & anti-reentrancy)
  - `test_content_rules` (**11/11** — enemy/boss dispatcher, `reborn` prio 1000, revive chain `13 > 12 > 11 > 10`, fatal chain `20 > -99 > -100`, all 8 core + 22 addon bonds, items, garrisons, bands, choices)
  - `test_kits` (**12/12** — all 22 official token archetypes incl. heal drone, Muelsyse clone copy, mines, Vigil wolf, Yan Guard + 28 native C23 operator kit archetypes & 282-chess zero-error resolution)
  - `test_live_match` (**995/995** — complete 9-phase `ShLiveMatch` + browser-exact `m.public`/`m.private`/`m.field`/`b.start`/`m.result` schemas + 16 `g.*` JSON commands + native C AI bots + `ShStateDelta` + CRC-32 checkpoints; **100 full 5-round 4p bot matches in 0.18–0.19 s = 518–555 matches/s, 6.2 MiB RSS**)
  - `test_cluster` (**461/461** — pure-C23 FIPS 180-4 SHA-256 & HMAC-SHA256, `ShTicketAuthority`, `ShRpcAuth` + `ShNonceCache`, `ShLinkAuth`, 5 s `ShOnlineLimit` hot-reload, rotating `id1.*` identity cookies, 15-field `rc1.*` match receipts & 24 KiB chunker; byte-exact vs Node `crypto.createHmac`)
  - `test_persist` (**349/349** — zero-dep Redis RESP2 TCP client + `ShPersister` lobby/session/room/checkpoint persistence + atomic `fsync+rename` disk fallback)
  - `test_pool` (**312/312** — NUMA work-stealing pool + AVX2/FMA RL kernels `<1e-5` maxErr)
  - `test_lobby` (**11/11** — O(1) caps, room invariants, 40-trial brute-force DP matchmaking oracle, `ClusterDirectory`)
  - `test_net` (**12/12** — AVX2 WS mask, RFC 6455, UTF-8, `wsLanes` ring/merge/gap, `stateDelta` verified vs `shared/stateDelta.js` `StateReceiver`, `OP.FANOUT`)
  - `test_match_pool` (**114,590/114,590** — exact Mulberry32 `SharedPool`/`SharedItemPool`/`splitPoolGroup`, prep economy, CRC32 flat checkpoints)
  - `test_bot` (**96/96** — bitmask contact repair, 64-tick early prune, boss leak formula, 1T/4T rehearsal parity)
  - `test_wire` (**4,094/4,094** — `ShGameData` + wire-exact `b.snap`/`b.ev`/`b.damage`/`b.sync`/`b.ext` verified via `JSON.parse`)
  - `test_server` (**753/753** — live TCP loopback zero-Node E2E: RFC 7692 `permessage-deflate`, browser HTTP routes + `sendfile`, coop lobby/matchmaker, full live match with official 13-stage/282-chess/115-item `data/*.json`, multi-role `/healthz` 404/200 policy, signed `/_cluster/rpc` + replay defense, `game-node` `/_cluster/rpc/prepare` + `/_cluster/game` `cluster.bind`, coordinator `/_cluster/link` binary mux, `onlineLimit` hot-reload, real `POST /api/identity` `id1.*` cookies, `m.receipt` / `rc.verify`, and disk CRC-32 checkpoint round-trip, **0 fd leaks**)
  - **Real Google Chrome Full-Stack E2E** — Headless Chrome against zero-Node `stronghold_server --ws-compression on --disk-persist`: `welcome` + `pong.loadState="normal"` (`服务 正常`), `INFO_CHECK → BAND_DRAFT → SP_DRAFT → PREP` (real Chinese operator & item shop cards, `g.buy`, `g.move` board deploy, CRC-32 `cp/m1.bin` persisted) → `COMBAT` (`m.field` + `b.snap` + `b.damage` live on PixiJS WebGL canvas) with **0 JavaScript errors**.

### 2. Head-to-Head Speedups (JS vs Pure C23 `AVX2`, Pinned CPUs)
| Workload | JS (`c6f76bcd4`) | Pure C23 | Speedup |
|---|---:|---:|---:|
| Official 13-stage Grid SPFA FlowFields | 10.45 ms | **1.58 ms** | **6.60×** |
| Full Battle Sim (32× 24-enemy via N-API, 1,253 ticks each) | 133.56 ms | **10.30 ms** | **12.97×** |
| Full Battle Sim (Pure C23 zero-malloc reset, 1-core, **`5.06M ticks/s`**) | 133.56 ms | **7.93 ms** | **16.84×** |
| Heavy Multi-Lane Wave (16× 60-enemy 8-ally, Pure C23 1-core) | 154.05 ms | **15.19 ms** | **10.14×** |
| RL Transformer Linear SGEMM (`48×192×576 × 200`, AVX2+FMA) | 1,209.68 ms | **19.70 ms** (17.3 ms pure C, **122.8 GFLOP/s**) | **61.39×** |

### 3. Multi-Core 3,000-Match Scaling & Memory Footprint (64-Core x86-64 Server)
With lazy CoW `ShGrid`, shared immutable `ShWaveTemplate`, compact structs (`ShBattle = 3.51 KB`, `ShUnit = 832 B`, `ShRoute = 216 B` with free-list recycling), thread-local `ShTickWorkspace`, and NUMA-aware lock-free `ShBattlePool`:

| Workload (64-Core x86-64) | 1 Thread | 4 Threads | 8 Threads | 16 Threads | 32 Threads |
|---|---:|---:|---:|---:|---:|
| **Online 3,000 Live Matches** (30 Hz = 33.3 ms budget) | **2.13 ms/frame** (6.4%) | **0.54 ms/frame** (1.6%) | **0.36 ms/frame** (1.1%) | **0.17 ms/frame** (0.5%) | **0.18 ms/frame** (0.5%) |
| **3,000 Live Matches Memory (`VmRSS`)** | **115.9 MB** (**39.5 KB/battle**) | **121.6 MB** | **122.8 MB** | **124.2 MB** | **129.1 MB** |
| **3,000 Full 24-Enemy Battles** (3.76M ticks, `hashMismatches=0`) | **3,452 battles/s** (4.33M t/s) | **13,540 battles/s** (16.97M t/s) | **27,308 battles/s** (34.22M t/s) | **53,353 battles/s** (66.85M t/s) | **103,067 battles/s** (**129.14M t/s**) |

### 4. Full-Stack Server Subsystems (3,000+ Matches / 10,000+ Players / 1,000+ Bots)
| Subsystem | Scale / Workload | Pure C23 Throughput / Latency | RSS Footprint |
|---|---|---|---|
| **Coop Lobby (`sh_lobby`)** | 3,000 rooms + 10,000 sessions + 1,000 bots | 20p cap check **111 ns**, `room.list` cache **51 ns**, 10k 1 Hz presence **2.37 µs**, `room.state` JSON **853 ns** | **11.08 MB** |
| **Exact Matchmaker (`ShMatchmaker`)** | 2,000 multi-cap & party players (bitset DP) | Full `pumpPools()` **678 µs** (**1,476 pumps/s**) | included above |
| **Cluster Directory (`ShClusterDir`)** | 32 game nodes `prepare+commit+release` | **384 ns/op** (**2.61M cycles/s**) | < 1 MB |
| **SIMD WebSocket + UTF-8 (`sh_net`)** | 16 KiB frames (AVX2) | WS Mask **78.4 GB/s** (**28.7×** scalar), UTF-8 **122.7 GB/s** | 0 B |
| **`wsLanes` Ring + Merger (`ShLaneBundle`)** | 10,000 live dual-lane bundles | **28.1M lane ops/s** (48.2M warm) | **51.65 MB** (`5.29 KB/bundle`) |
| **`stateDelta` Batch Fanout (`ShStateDelta`)** | 3,000 rooms × 35,964 sockets (`m.public`+`m.private`) | **662,584 deliveries/s** (**93.2%** wire reduction) | **125.3 MB** (zero leak) |
| **Frame Inspector / Link / RateLimit** | C2S/S2C JSON + `OP.FANOUT` 16× + 32B bucket | Inspect **87.8 ns** (11.4M/s), `OP.FANOUT` **93.6M/s**, RateLimit **1.4 ns** (730M/s) | 32 B/conn |
| **Match Economy & Pools (`sh_match`)** | 3,000 matches (12,000 seats, 87k prep ops + CRC32) | **78.4 ms** (**38,289 matches/s**, **1.11M ops/s**) | **105.0 MB** (`35.8 KB/match`) |
| **Combat Wire Streamer (`sh_wire`)** | 3,000 live battles × 10 Hz (`30,000 b.snap` frames) | **31.7 ms** (**945,334 snaps/s**, **507.8 MB/s**, **1.06 µs/snap**) | 0 B/snap |
| **1,000 Online Bots (`sh_bot`)** | 1,000 bots × bitmask formation repair (4T) | **16.6 ms** (**60,298 bots/s**, 3.80× scaling) | < 2 MB |
| **1,000 Online Bots Rehearsal (`sh_bot`)** | 1,000 bots × 8 candidates = 8,000 battles (4T, 64t prune) | **551.8 ms** (**1,812 bots/s**, **14,498 rehearsals/s**) | **5.1 MB** |
| **Standalone `epoll` Server (`sh_server`)** | 64 live TCP WebSocket clients loopback E2E | **p50 RTT 21 µs**, **p99 RTT 25 µs**, **48,295 msg/s** | Zero Node/OpenSSL |

---

## Quick Start

### Build Everything (Zero external dependencies — only `gcc`/`clang` + optional `node`)
```bash
bash scripts/build.sh
# Produces:
#   build/libstronghold.a         (static C23 library)
#   build/libstronghold.so        (shared library for Python ctypes / C FFI)
#   build/stronghold_engine.node  (Node.js N-API 8 native addon)
#   build/stronghold_server       (standalone pure-C23 epoll WebSocket + HTTP server)
#   build/test_{core,pool,lobby,net,match_pool,bot,wire,server}
#   build/bench_{throughput,lobby,net,bot}
```

### Run Standalone or Multi-Role Zero-Node Pure-C23 Server
```bash
# Single-process standalone server (zero Node.js, serves browser UI directly)
./build/stronghold_server \
  --port 3000 \
  --repo /path/to/Stronghold-Protocol \
  --data /path/to/Stronghold-Protocol/data \
  --public /path/to/Stronghold-Protocol/public \
  --ws-compression on \
  --disk-persist /var/lib/stronghold-checkpoints \
  --max-conns 16384 \
  --threads 16

# Multi-role cluster deployment (coordinator / game-node / ingress)
./build/stronghold_server --role coordinator --port 3000 \
  --cluster-secret "$ARK_CLUSTER_SECRET" \
  --redis-url "redis://127.0.0.1:6379/0" \
  --limit-file /etc/stronghold/online-limit.json

./build/stronghold_server --role game-node --port 3101 --node-id game-1 \
  --cluster-secret "$ARK_CLUSTER_SECRET" \
  --data /path/to/Stronghold-Protocol/data --threads 16
```

### Run Full Verification & Benchmarks
```bash
export SP_DATA_DIR=/path/to/Stronghold-Protocol/data
for t in test_core test_pool test_lobby test_net test_match_pool test_bot test_wire \
         test_hooks test_mechanics test_skills test_data test_content_core \
         test_content_rules test_kits test_live_match test_cluster test_persist test_server; do
  ./build/$t
done
SP_ROOT=/path/to/Stronghold-Protocol node test/parity/run_parity.mjs
GOLDEN_FULL=1 GOLDEN_ALL_MATCHES=1 SP_ROOT=/path/to/Stronghold-Protocol node test/golden/run_golden_check.mjs
PYTHONPATH=python python3 test/parity/test_python.py
SP_ROOT=/path/to/Stronghold-Protocol node test/bench/bench_all.mjs
```

### Plug-and-Play Node.js & Browser WASM Usage
```js
import { createBackend, createWasmBackend } from 'stronghold-engine-c';

// Server-side Node.js: SP_ENGINE_BACKEND=js | c | diff | auto
const engine = await createBackend({ mode: process.env.SP_ENGINE_BACKEND ?? 'auto' });
const battle = engine.createBattle({ seed: 2026, rows, players, allies, spawns });
const snapJson = battle.emitSnap('f0');   // Direct C linear-memory b.snap JSON
battle.reset(2027);                       // Zero-malloc deterministic reset

const delta = engine.createStateDelta();  // Zero-GC C arena stateDelta batcher
const lobby = engine.createLobby();       // O(1) Coop Lobby & listed directory

// Browser client local replica (falls back cleanly if WASM unavailable)
const wasmEngine = await createWasmBackend('/stronghold_engine.wasm');
```

### Zero-Copy Python RL Usage
```python
import numpy as np
from stronghold_engine import StrongholdC

sh = StrongholdC()
out = sh.sgemm_nt(A, B, bias)  # Register-blocked AVX2+FMA SGEMM directly on float32 NumPy arrays
```

---

## Architecture

See [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) for the complete pure-C23 module map, memory/NUMA design, wire compatibility guarantees, and browser WASM integration details.
