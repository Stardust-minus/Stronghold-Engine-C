# Stronghold-Engine-C Architecture

## 1. Design Principles

1. **Single Source of Truth (`Stronghold-Protocol` `c6f76bcd4`)**:
   Every mathematical operation, tick phase, RNG draw, tie-break order, `stateHash` digest, and wire JSON/binary frame matches the reference protocol bit-for-bit.
2. **Strict IEEE-754 Determinism Separation**:
   - All deterministic simulation, match pool, bot rehearsal, and wire translation units compile with `-std=c23`/`-std=c2x -O3 -ffp-contract=off -fno-fast-math` (strict IEEE-754 rounding, zero FMA contraction, AVX2 4-wide exact non-FMA FP64 SIMD).
   - RL neural inference kernels (`src/core/rl_kernels.c`) live in an isolated translation unit compiled with `-mavx2 -mfma` so hardware FMA never perturbs deterministic combat math.
3. **Zero-Dependency, Multi-Target Portability**:
   - All core modules use only standard C23/C17 headers (+ optional POSIX/Linux `pthread`/`epoll`/`sendfile` for the multi-core pool and standalone server) with zero external library dependencies (no OpenSSL, no `libuv`, no `node-gyp`, no `cmake`).
   - Compiles into:
     - `build/stronghold_server` (standalone pure-C23 Linux `epoll` WebSocket + HTTP static + Coop Lobby server)
     - `build/libstronghold.a` / `build/libstronghold.so` (C/C++/Python `ctypes` library)
     - `build/stronghold_engine.node` (Node.js N-API 8 native addon)
     - `build/stronghold_engine.wasm` (standalone browser local-replica WebAssembly via `emcc` or `clang --target=wasm32`)
4. **L3-Resident Memory Architecture for 3,000+ Concurrent Matches & 10,000+ Players**:
   - Thread-local `ShTickWorkspace` (passed as a pointer per step/run so zero `-fPIC` TLS lookups occur in hot loops).
   - Lazy Copy-on-Write `ShGrid` + lock-free shared prewarmed SPFA cache (`sh_grid_prewarm`).
   - Lock-free shared immutable `ShWaveTemplate` + `ShGameData` (one copy shared across all 3,000+ matches).
   - Compact structs (`ShBattle = 3.51 KB`, `ShUnit = 832 B`, `ShRoute = 216 B` with intrusive free-list recycling) keeping 3,000 live mid-combat battles in **115.9 MB RSS** (`39.5 KB/battle`).
   - Zero-malloc `sh_battle_reset` for microsecond bot rehearsal & RL episode resets.

## 2. Repository Layout

```text
include/stronghold/
  sh_types.h       Fixed-width ABI enums, constants, 64-bit unit flag bitmask
  sh_detmath.h     Bit-exact IEEE-754 math (fdlibm 5.3 + Dekker double-double)
  sh_rng.h         Bit-exact Mulberry32 PRNG, seed derivation, Fisher-Yates shuffle
  sh_grid.h        19x21 Grid, directions, SPFA flow fields, shared prewarm cache
  sh_sim.h         ShBattle (3.52 KB), ShUnit (832 B), ShRoute (216 B), ShWaveTemplate, syncHash
  sh_hooks.h       47-event priority Hook Bus, (due,seq) Timer Scheduler, injury/element/status APIs
  sh_mechanics.h   Displacement (push/pull/shift), Fear/Attract movement, Portal Pickup, 6 Terrains & Crates
  sh_skills.h      Full Skill Runtime (duration/ammo/charges/toggle/passive/instant) & 10 Profession Archetypes
  sh_pool.h        NUMA-aware cache-line-padded lock-free work-stealing ShBattlePool
  sh_rl.h          Register-blocked AVX2+FMA SGEMM / LayerNorm / GELU / MHSA kernels
  sh_lobby.h       O(1) Coop Lobby, cap counters, listed room dir, bitset-DP ShMatchmaker, ShClusterDir
  sh_net.h         AVX2 WS RFC 6455 & UTF-8, wsLanes ring/merger, ShStateDelta arena, LinkCodec, RateLimit
  sh_match.h       Bit-exact SharedPool / SharedItemPool / static split, prep economy, CRC32 checkpoints
  sh_bot.h         Bitmask formation contact repair & zero-IPC parallel rehearsal engine
  sh_wire.h        Shared ShGameData registry & zero-alloc b.snap / b.ev / b.damage / b.sync / b.ext emitters
  sh_data.h        Zero-dep pure-C23 data/*.json loader & lock-free shared ShDataStore (7.55 MB)
  sh_content.h     Stage devices (airflow/crate/turret/salt-cannon/mound), genericKit & zero-JS Plugin DSL VM
  sh_content_rules.h  Official enemies, bosses, 8 core + 22 addon bonds, items, garrisons, bands & choices
  sh_kits.h        Official 22 token archetypes, shared kit primitives & native C23 operator kit registry
  sh_live_match.h  Zero-Node 9-phase live match state machine, 16 g.* commands, AI bot turns & wire emitters
  sh_server.h      Standalone Linux epoll WebSocket + HTTP sendfile + Coop Lobby + LiveMatch server API

src/
  core/
    detmath.c      Bit-exact math (SSE4.1 roundsd + SSE2 exact FP64)
    rng.c          Mulberry32 PRNG & deriveSeed
    grid.c         SPFA flow fields, path smoothing, lock-free read-only prewarm cache
    body.c         Unit body & collider geometry
    buffs.c        Buff & status aggregation
    units.c        Unit defaults, stat aggregation & range bitmaps
    attack.c       Damage mitigation, reduction_group, loseHp, shields, healing, full elemental bursts
    hooks.c        47-event priority Hook Bus (MAX_HOOK_DEPTH) & deterministic (due,seq) scheduler
    displacement.c Bit-exact forceLevel / PUSH_TILES_EFFECT / 0.1-tile passability stepping
    fear.c         10-tile 90-deg fear away-fan, 5-step BFS & attract movement
    terrains.c     Portal telin->telout pickup, all 6 stage terrains & destructible crates
    skills.c       Full duration/ammo/charges/toggle/passive/instant/TAKE_DAMAGE/overdrive runtime
    professions.c  Boomerang, chain, medic modes, drone ramp, mystic, dollkeeper, musha/reaper, merchant, bard, fortress
    battle.c       Core 15-phase tick loop, AVX2 exact walk, lazy CoW grid, ShWaveTemplate, zero-malloc reset
    sync_hash.c    Murmur3-32 stateHash (bit-exact with server/sim/syncHash.js)
    pool.c         NUMA-aware lock-free work-stealing thread pool + sh_pool_parallel_for
    rl_kernels.c   Register-blocked 3x4 / 6x16 AVX2+FMA SGEMM, vectorized LayerNorm/GELU/MHSA
    lobby.c        O(1) Coop Lobby, listed room dir, uint32 bitset 0/1 subset-sum DP matchmaker, ClusterDir
    net_stack.c    AVX2 WS masking/framing/UTF-8, wsLanes ring/merger, zero-GC ShStateDelta, LinkCodec
    match_pool.c   SharedPool, SharedItemPool, dealByTier/splitPoolGroup, prep economy, CRC32 checkpoints
    bot_engine.c   7-word 399-tile bitmask formation contact repair & 64-tick pruned parallel rehearsal
    combat_wire.c  Shared ShGameData + fast custom fixed-point b.snap/b.ev/b.damage/b.sync/b.ext encoders
    data_loader.c  Zero-dep RFC 8259 arena JSON loader for all 12 official data/*.json files + SPFA prewarm
    content_core.c Stage devices (airflow/crate/turret/salt-cannon/mound) & blackboard genericKit/genericTalents
    content_dsl.c  Zero-JS Plugin DSL sandbox VM (12 triggers/6 conds/12 actions/8000 budget/anti-reentrancy)
    content_enemies.c  Global enemy & boss_1..10 dispatcher (reborn prio 1000, erosion immunity, parts)
    content_rules.c    8 core + 22 addon bonds, items (fatal/revive prio), garrisons (weakness), bands, choices
    content_tokens.c   All 22 official token IDs & 7 full token runtimes (heal drone, clone copy, mines, Yan Guard)
    content_kits.c     Shared kit primitives & 28 native C23 operator kit archetypes + 282-chess fallback
    live_match.c   Complete 9-phase zero-Node live match engine, 16 g.* commands, AI bot turns & CRC32 checkpoints
    epoll_server.c Embedded SHA-1/Base64 RFC 6455 handshake, epoll reactor, sendfile static server, 30 Hz live matches
  server_main.c    Standalone CLI server executable (`build/stronghold_server --data <dir> --public <dir>`)
  bindings/
    napi/addon.c   Zero-dependency Node.js N-API 8 bindings
    wasm/wasm_exports.c  48 freestanding browser local-replica WASM exports

js/
  index.js, backend.js, native.js, diff.js, wasm.js   Plug-and-play Node.js & Browser WASM adapters
  adapters/{detmath,grid,stateTransport,lobby}.js     Drop-in Stronghold-Protocol production adapters

python/
  stronghold_engine/__init__.py                       Zero-copy Python ctypes + NumPy wrapper

test/
  c/               11 pure-C23 unit/integration/E2E test suites
  parity/          JS vs C bit-exact Shadow Diff + StateReceiver wire parity + Python parity
  golden/          Real Stronghold-Protocol 291-scenario Golden Corpus verification harness (`diffs === 0`)
  bench/           JS vs C23 + 3,000-match + lobby + net + 1,000-bot benchmarks
```

## 3. Client Architecture (Browser Local-Replica WASM + Compatible UI)

- **Server**: 100% pure C23 (`build/stronghold_server` or embedded via N-API). Speaks the exact existing wire protocol (`m.public`, `m.private`, `m.state` delta patches, `<seq>|` `wsLanes`, `room.state`, `room.list`, `presence.state`, `queue.state`, `b.snap`, `b.ev`, `b.damage`, `b.sync`, `b.ext`), so the existing browser UI (`public/`) connects with zero protocol breakage.
- **Browser Client Compute**: The deterministic C23 core (`detmath`, `rng`, `grid`, `battle`, `sync_hash`, `combat_wire`) exports 48 freestanding `sh_wasm_*` functions via `src/bindings/wasm/wasm_exports.c` and `js/wasm.js` (`createWasmBackend`), allowing browser local battle replicas to run in WebAssembly bit-identical to the C server with zero GC stutter.
- **Browser UI / Rendering**: Remains native HTML/CSS/WebGL2 in `public/`, served directly via zero-copy `sendfile()` from `build/stronghold_server --public <dir>`.
