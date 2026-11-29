# Stronghold-Engine-C Architecture & Roadmap

## 1. Design Principles

1. **Single Source of Truth (`Stronghold-Protocol` `c6f76bcd4`)**:
   Every mathematical operation, tick phase, tie-break order, and `stateHash` digest matches the JS reference engine bit-for-bit.
2. **Strict IEEE-754 Determinism Separation**:
   - All core simulation units (`src/core/{detmath,rng,grid,body,buffs,units,attack,battle,sync_hash}.c`) compile with `-std=c11 -O3 -ffp-contract=off -fno-fast-math`.
   - RL neural inference kernels (`src/core/rl_kernels.c`) live in a separate translation unit compiled with `-mavx2 -mfma` (on x86-64) so hardware FMA never perturbs deterministic combat math.
3. **Zero-Dependency, Multi-Target Portability**:
   - `src/core/` uses only standard C11 headers (`stdint.h`, `stdbool.h`, `stddef.h`, `math.h`, `stdlib.h`, `string.h`) with zero POSIX/OS dependencies.
   - Compiles identically into:
     - `libstronghold.a` / `libstronghold.so` (C/C++/Python `ctypes`)
     - `stronghold_engine.node` (Node.js N-API 8 native addon, no `node-gyp`)
     - `stronghold_engine.wasm` (standalone WebAssembly via `emcc` or `clang --target=wasm32`)
4. **Plug-and-Play Backend Switching**:
   - `SP_ENGINE_BACKEND=js|c|diff|auto` allows instant A/B switching, safe fallback when native binaries are absent, and Shadow/Diff tick-by-tick `stateHash` auditing in CI or canary traffic.

## 2. Repository Layout

```
include/stronghold/
  sh_types.h      Fixed-width ABI enums, constants, 64-bit unit flag bitmask
  sh_detmath.h    Bit-exact IEEE-754 math (fdlibm 5.3 + Dekker double-double)
  sh_rng.h        Bit-exact Mulberry32 PRNG & seed derivation
  sh_grid.h       19x21 Grid, directions, SPFA flow fields, path smoothing, range keys
  sh_sim.h        ShBattle, ShUnit, ShBuff, ShProjectile, ShRoute, syncHash
  sh_rl.h         AVX2/FMA RL inference kernels & batch battle stepper
src/core/
  detmath.c       Port of server/sim/detmath.js
  rng.c           Port of server/sim/rng.js
  grid.c          Port of server/sim/grid.js + dir.js + targeting.js absoluteRangeKeys
  body.c          Port of server/sim/body.js
  buffs.c         Port of server/sim/buffs.js + battle/status.js
  units.c         Port of server/sim/units.js
  attack.c        Port of server/sim/attack/{calculation,hit,health,heal,element,effects}.js
  battle.c        Port of server/sim/Battle.js + battle/{lifecycle,spawns,deploy,blocking,queries}.js + ai.js + projectiles.js
  sync_hash.c     Port of server/sim/syncHash.js
  rl_kernels.c    SIMD SGEMM / LayerNorm / GELU / Multi-Head Self-Attention / batch battle step
src/bindings/
  napi/addon.c    Zero-dependency Node.js N-API 8 bindings
  wasm/wasm_exports.c  Freestanding WASM exports
js/
  index.js, backend.js, native.js, diff.js  Plug-and-play JS/C/Diff adapter
python/
  stronghold_engine/__init__.py             Zero-copy Python ctypes + NumPy wrapper
```

## 3. Phased Migration Roadmap

- **Phase 1 (Completed in v0.1.0)**:
  - Bit-exact C11 foundation (`detmath`, `rng`, `dir`, `grid`, `body`, `syncHash`, `mitigate`).
  - Cache-hot C11 `ShBattle` core engine (all 15 tick phases, blocking, spatial enemy index, projectiles, skills, buffs/statuses, elements, redeploys).
  - Node.js N-API addon, Python `ctypes`+NumPy bindings, WASM export layer, and `SP_ENGINE_BACKEND=js|c|diff` Shadow Diff harness.
  - Verified bit-exact `stateHash` parity (0 mismatches across 747-tick & 1,253-tick battles, 22k+ detmath vectors, all 13 official stages).
- **Phase 2 (Next — CombatEngine Wire Integration & Data Registry)**:
  - Binary/packed `GameData` compiler (`data/*.json` -> compact C struct tables with dense integer IDs) so `BattleSpec` JSON instantiates directly into `ShBattle` without per-unit JS marshalling.
  - Snapshot & client event ring buffer (`snapshot.c`, `events.c`, `damageBoard.c`) matching `server/match/combat/engine.js` wire format (`CombatEngine` drop-in `SP_COMBAT_BACKEND=js|c|diff`).
  - Core mechanics completion: displacement/push-pull (`displacement.c`), fear/attract movement (`fear.c`), scheduled callbacks & hook bus (`hooks.c`), stage devices/airflow/salt cannon (`devices.c`).
- **Phase 3 (Content Scripts & Profession/Enemy/Bond Coverage)**:
  - Port profession profiles (`professions.c`), generic enemies/archetypes (`content/enemies/`), bonds/bands/items/garrisons/bosses/tokens, and operator kits in priority order (RL active pool -> all 5 official versions), gated by full golden test regression (`test/golden.test.js` 10/10 exact hash match).
- **Phase 4 (RL Native C `Match` + Zero-IPC Multi-Threaded `VecEnv`)**:
  - Port `server/match` economy/shop/prep/bot/rehearsal loop and `rl/spec.mjs` observation encoder into C11, exposing a thread-pooled Python `VecEnv` directly over NumPy buffers + AVX2/FMA policy forward pass.
