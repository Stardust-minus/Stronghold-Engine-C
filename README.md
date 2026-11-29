# Stronghold-Engine-C

Pure **C23** (auto-detects `-std=c23` / `-std=c2x` on GCC 13+, fallback `-std=c17`) high-performance deterministic simulation and RL compute engine for **Stronghold Protocol: Alliance (卫戍协议：盟约)**, targeting bit-exact parity with [`Stronghold-Protocol` (`c6f76bcd4`)](https://github.com/Stardust-minus/Stronghold-Protocol).

Designed to be **plug-and-play** for both:
- **Online Node.js Server (`Stronghold-Protocol`)** via a zero-dependency **N-API** native addon (`stronghold_engine.node`) with single-call binary TypedArray packing (`battleCreatePacked`) and instant `SP_ENGINE_BACKEND=js|c|diff|auto` switching.
- **RL Training & Evaluation (`Stronghold-RL`)** via direct in-process **Python `ctypes` + NumPy** (`libstronghold.so`, **>4.0M ticks/s** pure C23 battle throughput) and **AVX2/FMA SIMD** neural inference kernels.
- **Portable WebAssembly (`WASM`)** — the entire `src/core/` simulation core is freestanding C with zero OS/POSIX dependencies.

---

## Verified Parity & Benchmarks (Pinned CPUs, x86-64 GCC 13.3 `-std=c2x` + Node v25.9)

### Bit-Exact Determinism Parity vs `Stronghold-Protocol` (`c6f76bcd4`)
All core simulation translation units compile with `-ffp-contract=off -fno-fast-math` (strict IEEE-754 rounding, zero FMA contraction; hardware SSE4.1 `roundsd` & SSE2 packed IEEE-754 `divpd`/`mulpd`/`addpd`):
- **`detmath`** (`hypot`, `roundHalfEven`, `powi`, `sin`, `cos`, `atan2`): **22,314 / 22,314** checks **bit-for-bit identical** (64-bit IEEE-754 pattern match).
- **`rng`** (Mulberry32 + `deriveSeed`): **10,005 / 10,005** checks **bit-for-bit identical**.
- **`Grid`** (SPFA flow fields, preference smoothing, `waypoints`, `findPath`, `fieldLength`, `straightClear`, crate rerouting across all **13 official stages**): **466 / 466** checks **100% identical**.
- **Damage mitigation** (`phys`, `arts`, `true`, `elemental`): **100% bit-for-bit identical**.
- **End-to-End Battle Shadow Diff** (`stateHash` verified on **every tick**):
  - Single-lane 8-enemy combat: **747 / 747 ticks, 0 hash mismatches**.
  - Multi-row diagonal 24-enemy 4-ally combat (with ranged blocking & redeploy): **1,253 / 1,253 ticks, 0 hash mismatches** (`finalHash = 4009613671`).
  - Heavy 4-lane 60-enemy 8-ally combat: **1,290 / 1,290 ticks, 0 hash mismatches** (`finalHash = 1282328617`).

### Head-to-Head Speedups (JS vs Pure C23 `AVX2`, Pinned CPUs)
| Workload | JS (`c6f76bcd4`) | Pure C23 (`.node` / `.so`) | Speedup |
|---|---:|---:|---:|
| Official 13-stage Grid SPFA FlowFields | 10.80 ms | **1.53 ms** | **7.06×** |
| Full Battle Simulation (32× 24-enemy via N-API, bit-exact 1,253 ticks each) | 134.39 ms | **10.71 ms** | **12.55×** |
| Full Battle Simulation (Pure C23 AVX2 1-core, **`4.84M ticks/s`**, `207 ns/tick`) | 134.39 ms | **8.29 ms** | **16.21×** |
| Heavy Multi-Lane Wave (16× 60-enemy, 8-ally Pure C23 AVX2 1-core) | 154.05 ms | **15.04 ms** | **10.24×** |
| RL Transformer Linear SGEMM (`48×192×576`, AVX2+FMA) | 1,218.11 ms | **35.51 ms** | **34.30×** |

### Multi-Core 3,000-Match Throughput (64-Core x86-64 Server)
With thread-local `ShTickWorkspace` (`sizeof(ShBattle) = 7.30 KB`), shared lock-free prewarmed `ShGrid` SPFA cache, and persistent `pthread` `ShBattlePool` (`SH_ISA=avx2`, empirically **+10%–35% faster** than AVX-512 on modern x86-64 CPUs):

| Workload (64-Core x86-64) | 1 Thread | 4 Threads | 8 Threads | 16 Threads | 32 Threads |
|---|---:|---:|---:|---:|---:|
| **Online 3,000 Live Matches** (30 Hz = 33.3 ms/frame budget) | **3.23 ms/frame** (9.7%) | **0.83 ms/frame** (2.5%) | **0.40 ms/frame** (1.2%) | **0.23 ms/frame** (0.7%) | **0.17 ms/frame** (0.5%) |
| **3,000 Full 24-Enemy Battles** (3.76M ticks, `hashMismatches=0`) | **3,054 battles/s** (3.83M t/s) | **12,440 battles/s** (15.59M t/s) | **24,581 battles/s** (30.80M t/s) | **48,570 battles/s** (60.86M t/s) | **96,345 battles/s** (**120.72M t/s**) |

---

## Quick Start

### Build (Zero external dependencies — no `node-gyp`, no `cmake`, no `make` required)
```bash
bash scripts/build.sh
# Produces:
#   build/libstronghold.a         (static C11 library)
#   build/libstronghold.so        (shared library for Python ctypes / C FFI)
#   build/stronghold_engine.node  (Node.js N-API native addon)
#   build/test_core               (pure C11 unit test binary)
```

### Run Tests & Benchmarks
```bash
./build/test_core                                  # Pure C11 unit & determinism tests
SP_ROOT=/path/to/Stronghold-Protocol node test/parity/run_parity.mjs  # Bit-exact JS vs C parity
PYTHONPATH=python python3 test/parity/test_python.py                  # Python ctypes + NumPy tests
SP_ROOT=/path/to/Stronghold-Protocol node test/bench/bench_all.mjs    # Head-to-head benchmarks
```

### Plug-and-Play Backend Switching (Node.js)
```js
import { createBackend, runShadowDiff } from 'stronghold-engine-c';

// Switch backends via SP_ENGINE_BACKEND=js | c | diff | auto (or explicit { mode })
const engine = await createBackend({ mode: process.env.SP_ENGINE_BACKEND ?? 'auto' });
console.log('Active backend:', engine.mode);

const battle = engine.createBattle({ seed: 2026, rows, players, allies, spawns });
const result = battle.runToEnd(90);
```

### Zero-Copy Python RL Usage
```python
import numpy as np
from stronghold_engine import StrongholdC

sh = StrongholdC()
out = sh.sgemm_nt(A, B, bias)  # Zero-copy AVX2/FMA SGEMM directly on float32 NumPy arrays
```

---

## Architecture & Roadmap

See [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) for the complete module layout, ABI contract, bit-exact determinism rules, and the phased migration roadmap covering content scripts (`devices`, `enemies`, `bonds`, `bosses`, `tokens`, `kits`) and full `Match` / C `VecEnv`.
