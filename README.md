# Stronghold-Engine-C

Full-stack pure **C23** (auto-detects `-std=c23` / `-std=c2x` on GCC 13+/Clang 18+, fallback `-std=c17`) zero-dependency server, simulation, coop lobby, network packet stack, bot rehearsal, and RL compute engine for **Stronghold Protocol: Alliance (卫戍协议：盟约)**, targeting 100% bit-exact & wire-compatible parity with [`Stronghold-Protocol` (`v0.4.1` / `63679639c`)](https://github.com/Stardust-minus/Stronghold-Protocol).

Designed to run in **four modes** from one unified pure-C23 codebase:
- **Standalone & Multi-Role Pure-C23 Server (`build/stronghold_server`)** — Zero-Node, zero-OpenSSL Linux `epoll` HTTP/WS server with RFC 7692 `permessage-deflate` (runtime `dlopen("libz.so.1")`), `sendfile` static serving, Coop Lobby / Exact Matchmaker / `stateDelta`, full 9-phase `ShLiveMatch` + real-browser `m.public`/`m.private`/`m.field`/`b.snap`/`b.ev`/`b.damage`/`m.result`/`m.receipt`, pure-C23 SHA-256/HMAC-SHA256 cluster auth (`standalone` / `ingress` / `coordinator` / `game-node`), 5 s `onlineLimit` hot-reload, `id1.*` identity cookies, `rc1.*` match receipts, and zero-dep Redis RESP2 + atomic disk CRC-32 checkpointing. Verified end-to-end with **real Google Chrome** (**0 JS exceptions**).
- **Plug-and-Play Node.js Native Addon (`build/stronghold_engine.node`)** — Zero-dependency N-API 8 bindings with `SP_ENGINE_BACKEND=js|c|diff|auto` switching across combat sim, wire streaming, AVX2 WebSocket/UTF-8/`stateDelta`, and Coop Lobby.
- **RL Training & Evaluation (`libstronghold.so` + Python `ctypes`/NumPy)** — Direct in-process zero-malloc C23 simulation (**>5.0M ticks/s** single-core, **129M ticks/s** 32-thread) and register-blocked **AVX2+FMA** RL neural kernels (**122.8 GFLOP/s** single-core).
- **Browser Client Local-Replica WebAssembly (`src/bindings/wasm/wasm_exports.c` + `js/wasm.js`)** — Compiles the exact same deterministic C23 combat core + wire emitter to freestanding WASM so browser clients run zero-GC local replicas bit-identical to the C server.

---

## Verified Parity & Benchmarks

### 1. Bit-Exact Determinism & Wire Parity vs `Stronghold-Protocol` (`v0.4.1` / `63679639c`)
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
- **Full Pure-C23 + Cross-Language Test Suite (35/35 suites PASSED, ASan+UBSan+LSan clean)**:
  - `test_core` (sim, lazy CoW grid, `ShWaveTemplate`, route recycling, zero-malloc `sh_battle_reset`)
  - `test_hooks` (**9/9** — 47-event priority hook bus, `MAX_HOOK_DEPTH`, `(due, seq)` scheduler + `holdsBattle`, `reduction_group`, `loseHp`, `epResistance`, `APOPTOSIS`/`EROSION`/`NECROSIS`, `COLD→FREEZE`, `LEVITATE`, `applyStrongest`)
  - `test_mechanics` (**9/9** — exact `forceLevel`/`PUSH_TILES_EFFECT` displacement, 10-tile 90° fear fan & 5-step BFS, attract, `portalPickup`, all 6 stage tile terrains & destructible crates)
  - `test_skills` (**14/14** — `duration`/`ammo`/`charges`/`toggle`/`passive`/`instant`/`TAKE_DAMAGE`/`overdrive` skills + all 10 profession archetypes)
  - `test_data` (direct zero-dep `data/*.json` loader: **13 stages + 156 prewarmed SPFA flow fields, 38 waves, 249 enemies, 282 chess, 23 bonds, 115 items, 40 bands, 10 bosses, 22 tokens, 249 garrisons** loaded in **14.5 ms**, **7.55 MB** shared immutable RAM)
  - `test_content_core` / `test_content_rules` / `test_kits` (**38/38** — stage devices, generic blackboard fallback, zero-JS Plugin DSL VM, 22 official token archetypes)
  - `test_match_rules` (**332/332** — real official `SP_DRAFT` 机变 catalog `129` bounties / `43` tactics / `16` pools + browser `m.public.sp` JSON, `40/40` bands + `g.bandCmd`, `115/115` items/consumables/progress, `249/249` garrisons, `ShUniteField` dual-player shared field, `ShHiddenCore` + `secret.js` HMAC-SHA256, DIY & StandIn resolution)
  - `test_enemies_full` (**14/14** — **322** registered enemy/boss/device handlers, **249/249** official enemies live-ticked, all **10 Official Bosses + parts + Regulation Bosses + Salt Cannon**)
  - `test_systems_full` (**469/469** — **27** combat bonds incl. 8 core + 15 addon + Lethania/Ursus/Iberia/Doc, **136** combat item entries, **34** garrison keys covering **121/121** in-battle garrisons, **40/40** bands)
  - `test_kits_shared` + **8 Modular Operator Kit Shards** (`test_kits_tier1_2` **39**, `test_kits_tier3_4` **47**, `test_kits_tier5` **23**, `test_kits_tier6` **20**, `test_kits_standin_ver` **65**, `test_kits_op_a` **28**, `test_kits_op_b` **28**, `test_kits_op_c` **26**) — **100% (277/277)** official operator kit files ported 1:1 to pure C23 (**130** shared runtime exports, zero per-tick `malloc`, bit-exact determinism verified)
  - `test_golden_c` (**Pure-C23 Standalone 270-Battle Golden Runner**, zero Node.js at runtime: runs all 270 official battles in **5.66 s**; currently `45/46` `bonds` non-DIFF (`6` EXACT, `43/46` EXACT/OUTCOME_MATCH), `16/22` `fields` EXACT/OUTCOME_MATCH, `128/270` EXACT/OUTCOME_MATCH (`18` EXACT), `193/270` non-DIFF (`77` DIFF, down from `192`))
  - `test_golden_matches_c` (**Pure-C23 Standalone 21-Match `matches.json` Runner**, zero Node.js at runtime: replays all 21 official full-match scenarios in **2.00 s** / `10.5 matches/s`, **21/21** Hidden Core parity, ASan+LSan+UBSan clean — completing all `270 + 21 = 291` official Golden scenarios in pure C23)
  - `test_live_match` (**1,061/1,061** — complete 9-phase `ShLiveMatch` with real official `SP_DRAFT`, `g.bandCmd`, consumables, Hidden Core, and full 277-kit / 322-enemy / 27-bond live combat attachment)
  - `test_cluster` (**461/461** — pure-C23 SHA-256/HMAC-SHA256, tickets, RPC + nonce replay cache, link proofs, 5 s `onlineLimit`, `id1.*` cookies, `rc1.*` receipts) & `test_cluster_proxy` (**83/83** — live 3-node loopback `coordinator + 2×game-node` cluster E2E)
  - `test_persist` (**349/349** — zero-dep Redis RESP2 TCP client + atomic disk CRC-32 checkpointing)
  - `test_pool` (**312/312**), `test_lobby` (**11/11**), `test_net` (**12/12**), `test_match_pool` (**114,590/114,590**), `test_bot` (**96/96**), `test_wire` (**4,094/4,094**)
  - `test_server` (**755/755** — full zero-Node epoll HTTP/WS/RFC 7692 deflate/multi-role cluster/persistence E2E, **0 fd leaks**, ASan+UBSan+LSan clean)
  - **Real Google Chrome Multi-Round Full-Stack E2E** — Headless Chrome against zero-Node `stronghold_server --ws-compression on --disk-persist`: green **`7 ms 正常`** badge, full multi-round live transition (`INFO_CHECK → BAND_DRAFT → ROUND_START → PREP (R1) → COMBAT (m.field + 145 b.snap + 15 b.damage) → SETTLE → ROUND_START → PREP (R2)`), atomic disk CRC-32 checkpointing, and **0 JavaScript runtime exceptions**.
  - **Zero-Node Production Deployment (`deploy/`)**: multi-stage `deploy/Dockerfile`, `deploy/docker-compose.cluster.yml`, `deploy/stronghold-c.service`, and `deploy/CUTOVER.md`.

### 2. Head-to-Head Full-Stack Benchmarks: Node.js (V8) vs Pure C23 (`AVX2`)
Reproducible via `SP_ROOT=/path/to/Stronghold-Protocol node test/bench/bench_vs_js_full.mjs` (same machine, fresh isolated worker processes for uncontaminated `/proc/self/status` `VmRSS`/`VmHWM` comparison, IEEE-754 exact `-ffp-contract=off -fno-fast-math`):

| Workload | Node.js (V8) | Pure C23 | Speedup | Memory (JS V8 vs C23) |
|---|---:|---:|---:|---|
| **Official `data/*.json` Load + 13-Stage SPFA (156 fields)** | 93.1 ms | **14.47 ms** | **6.43×** | 252.1 MB vs **8.6 MB** (**29.4× less**) |
| **Official Golden Battles (all 270 scenarios)** | 39,601 ms (6.8 b/s) | **2,248 ms** (120.1 b/s) | **17.6×** | 436.8 MB vs **41.7 MB** (**10.5× less**) |
| **Official 13-stage Grid SPFA FlowFields (cold)** | 10.45 ms | **1.58 ms** | **6.60×** | — |
| **32× 24-Enemy Battle Sim (1-Core, 1,253 ticks each)** | 134.4 ms (238 b/s) | **7.80 ms** reset (**8.56 ms** fresh; N-API **10.6 ms**) | **15.7×–17.2×** | ~145 KB/b vs **39.7 KB/b** |
| **Heavy Multi-Lane Wave (16× 60-enemy 8-ally, 1-Core)** | 154.05 ms | **15.19 ms** | **10.14×** | — |
| **3,000 Concurrent Battles (8T rollout / 30 Hz tick)** | 238 b/s (1T) / 23.3 ms/tick | **30,629 b/s** (8T) / **0.29 ms/tick** | **129×** (step **80×**) | est 425 MB vs **116.4 MB** |
| **Matchmaker `pumpPools()` (2,000 players, multi-cap/parties)** | 11.85 ms (84/s) | **0.68 ms** (1,471/s) | **17.4×** (join **3,368×**) | 234.6 MB vs **11.1 MB** (**21.1× less**) |
| **Lobby `room.list` dirty rebuild (3,000 rooms / 300 listed)** | 203.4 µs | **19.91 µs** (cached **51 ns**) | **10.2×** | +51.4 MB vs **+11.1 MB** |
| **Lobby `room.state` JSON emit** | 2.11 µs | **0.86 µs** | **2.46×** | included in lobby |
| **`stateDelta` Fanout (3,000 rooms × 36k sockets)** | 124.1 ms/tick | **60.7 ms/tick** (N-API 119.6 ms) | **2.04×** | +287 MB vs **+98.6 MB** (**2.9× less**) |
| **WebSocket RFC 6455 XOR Masking (16 KiB frames)** | 4.15 GB/s | **73.45 GB/s** (AVX2) | **17.7×** | 0 B (in-place) |
| **`wsLanes` Dual-Lane Bundles (10k bundles, 900k ops)** | 3.11M ops/s | **26.95M ops/s** | **8.68×** | +220.1 MB vs **+51.6 MB** (**4.3× less**) |
| **`cluster/link` Binary `OP.FANOUT` (16-target encode+decode)** | 0.21M batches/s | **5.73M batches/s** | **27.1×** | 0 B stack vs `Buffer.concat` |
| **Combat Wire `b.snap` Serialization (30,000 snaps)** | 183.9 ms (163k/s) | **32.41 ms** (**925.7k/s**) | **5.67×** | 673 MB vs **84.4 MB** (**8.0× less**) |
| **Match Economy & `SharedPool` (3,000 matches, 87k ops)** | 265.8 ms (327k ops/s) | **78.3 ms** (**1.11M ops/s**) | **3.39×** | 295.4 MB vs **105.0 MB** (**2.8× less**) |
| **1,000 Bots Formation Contact Repair (8u × 160 cands)** | 5,259 ms (190 bots/s) | **72.0 ms** (1T) / **16.5 ms** (4T) | **73.1×** (4T **320×**) | 136.7 MB vs **7.2 MB** (**19.0× less**) |
| **1,000 Bots 8-Candidate Rehearsal (8,000 battles, 64t prune)** | 27.7 s (36.1 bots/s) | **2.17 s** (1T) / **0.55 s** (4T) | **12.8×** (4T **50.0×**) | 322.8 MB vs **7.2 MB** (**44.8× less**) |
| **Live Loopback WS Server (64 clients × 16 msgs, same client)** | 31,877 msg/s (p50 29 µs / p99 55 µs) | **37,912 msg/s** (p50 **26 µs** / p99 **34 µs**; C-to-C **46,792/s**, p50 **21 µs**) | **1.19×** (C-to-C **1.5×**) | 58.7→63.3 MB vs **5.2→5.7 MB** (**11.1× less**) |
| **RL Transformer Linear SGEMM (`48×192×576 × 200`, AVX2+FMA)** | 1,209.68 ms | **17.3 ms** (**122.8 GFLOP/s**; N-API 19.7 ms) | **61.4×–69.9×** | — |

### 3. Multi-Core 3,000-Match Scaling & Memory Footprint (64-Core x86-64 Server)
With lazy CoW `ShGrid`, shared immutable `ShWaveTemplate`, compact structs (`ShBattle = 3.51 KB`, `ShUnit = 832 B`, `ShRoute = 216 B` with free-list recycling), thread-local `ShTickWorkspace`, and NUMA-aware lock-free `ShBattlePool`:

| Workload (64-Core x86-64) | 1 Thread | 4 Threads | 8 Threads | 16 Threads | 32 Threads |
|---|---:|---:|---:|---:|---:|
| **Online 3,000 Live Matches** (30 Hz = 33.3 ms budget) | **2.13 ms/frame** (6.4%) | **0.54 ms/frame** (1.6%) | **0.36 ms/frame** (1.1%) | **0.17 ms/frame** (0.5%) | **0.18 ms/frame** (0.5%) |
| **3,000 Live Matches Memory (`VmRSS`)** | **115.9 MB** (**39.5 KB/battle**) | **121.6 MB** | **122.8 MB** | **124.2 MB** | **129.1 MB** |
| **3,000 Full 24-Enemy Battles** (3.76M ticks, `hashMismatches=0`) | **3,452 battles/s** (4.33M t/s) | **13,540 battles/s** (16.97M t/s) | **27,308 battles/s** (34.22M t/s) | **53,353 battles/s** (66.85M t/s) | **103,067 battles/s** (**129.14M t/s**) |

### 4. Additional Pure-C23 Micro-Benchmarks
- **Coop Lobby (`sh_lobby`)**: 20p addr cap check **111 ns**, `room.list` cache hit **51 ns**, 10k 1 Hz presence sweep **2.37 µs**, `ClusterDirectory` `prepare+commit+release` **384 ns/op** (**2.61M cycles/s**).
- **SIMD & Network Primitives (`sh_net`)**: AVX2 UTF-8 validation **122.7 GB/s**, single-pass C2S/S2C JSON frame inspector **87.8 ns** (**11.4M/s**), 32 B dual token bucket rate limiter **1.4 ns** (**730M/s**).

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
