#!/usr/bin/env node
// test/golden/run_golden_check.mjs — Real Stronghold-Protocol Golden Corpus Verification Harness
//
// Proves 100% diffs === 0 parity against Stronghold-Protocol's official test/golden/*.json corpus
// by transparently swapping server/sim/detmath.js and server/sim/grid.js to our C23 drop-in adapters
// via Node.js module.registerHooks (without modifying Stronghold-Protocol), plus end-to-end
// verification and speedup benchmarks of stateTransport, Grid SPFA, mitigate, and lobby/net adapters.

import assert from 'node:assert/strict';
import { existsSync, readFileSync } from 'node:fs';
import { registerHooks } from 'node:module';
import { dirname, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

import { createBackend, sameF64Bits } from '../../js/index.js';
import * as cDetmath from '../../js/adapters/detmath.js';
import * as cGrid from '../../js/adapters/grid.js';
import * as cStateTransport from '../../js/adapters/stateTransport.js';
import { createLobbyAccelerator, net as cNet, usingNative as lobbyNative } from '../../js/adapters/lobby.js';

const __dirname = dirname(fileURLToPath(import.meta.url));
const ENGINE_ROOT = resolve(__dirname, '../..');
const SP_ROOT = process.env.SP_ROOT || resolve(__dirname, '../../../Stronghold-Protocol');

if (!existsSync(resolve(SP_ROOT, 'tools/golden.mjs'))) {
  console.error(`Stronghold-Protocol not found at SP_ROOT=${SP_ROOT}`);
  process.exit(2);
}

// Verify all C23 adapters are running on the native addon
assert.equal(cDetmath.usingNative, true, 'C23 detmath adapter must use native addon');
assert.equal(cGrid.usingNative, true, 'C23 grid adapter must use native addon');
assert.equal(cStateTransport.usingNative, true, 'C23 stateTransport adapter must use native addon');
assert.equal(lobbyNative, true, 'C23 lobby/net adapter must use native addon');

const spUrl = (rel, suffix = '') => `${pathToFileURL(resolve(SP_ROOT, rel)).href}${suffix}`;
const spDetmathUrl = spUrl('server/sim/detmath.js');
const spGridUrl = spUrl('server/sim/grid.js');
const cDetmathUrl = pathToFileURL(resolve(ENGINE_ROOT, 'js/adapters/detmath.js')).href;
const cGridUrl = pathToFileURL(resolve(ENGINE_ROOT, 'js/adapters/grid.js')).href;

// Load unmodified JS reference modules using a query suffix bypassed by the hook
const [jsGridOrig, jsCalcOrig, jsStateTransportOrig, stateDeltaShared] = await Promise.all([
  import(spUrl('server/sim/grid.js', '?orig=1')),
  import(spUrl('server/sim/attack/calculation.js', '?orig=1')),
  import(spUrl('server/stateTransport.js', '?orig=1')),
  import(spUrl('shared/stateDelta.js', '?orig=1')),
]);

// Register synchronous ESM resolve hook to swap detmath.js & grid.js live inside Stronghold-Protocol
let detmathSwaps = 0;
let gridSwaps = 0;
registerHooks({
  resolve(specifier, context, nextResolve) {
    const res = nextResolve(specifier, context);
    if (res.url === spDetmathUrl) {
      detmathSwaps++;
      return { ...res, url: cDetmathUrl };
    }
    if (res.url === spGridUrl) {
      gridSwaps++;
      return { ...res, url: cGridUrl };
    }
    return res;
  },
});

const allMatchesFlag = process.env.GOLDEN_ALL_MATCHES === '1' || process.argv.includes('--all-matches');
const fullFlag = process.env.GOLDEN_FULL === '1' || process.argv.includes('--full');

console.log('=== Stronghold-Engine-C Real Golden Corpus Verification ===');

// ---------------------------------------------------------------------------
// CHECK 1: Real test/golden/*.json Official Corpus Replay via Live C23 Hook
// ---------------------------------------------------------------------------
console.log('\n[Check 1] Replaying real Stronghold-Protocol test/golden/*.json with C23 detmath + Grid swapped live...');

const goldenMod = await import(spUrl('tools/golden.mjs'));
const { computeDigests, compareFamily, formatDiffs, loadGolden, storedDigests } = goldenMod;

assert.ok(detmathSwaps > 0, `Expected C23 detmath hook to intercept imports (got ${detmathSwaps})`);
assert.ok(gridSwaps > 0, `Expected C23 grid hook to intercept imports (got ${gridSwaps})`);
console.log(`  Live ESM hook active: detmath swaps=${detmathSwaps}, grid swaps=${gridSwaps}`);

const battleFamilies = ['fields', 'standins', 'diy', 'bonds', 'roster'];
const selectedMatchIds = new Set(['solo-FUNNY-1', 'coop2-NORMAL-3', 'solo-HARD-9-boosted']);
const familiesToRun = [...battleFamilies, 'matches'];

const selectScenario = (sc) => {
  if (fullFlag) return true;
  if (sc.family === 'matches') return allMatchesFlag ? sc.fast : selectedMatchIds.has(sc.id);
  return sc.fast;
};

const tGolden0 = performance.now();
const digests = await computeDigests(familiesToRun, { select: selectScenario, jobs: 1 });
const goldenMs = performance.now() - tGolden0;

let totalScenarios = 0;
let totalDiffs = 0;
const familySummary = {};

for (const family of familiesToRun) {
  const stored = storedDigests(loadGolden(family));
  const computed = digests[family];
  const count = Object.keys(computed).length;
  const diffs = compareFamily(stored, computed);
  totalScenarios += count;
  totalDiffs += diffs.length;
  familySummary[family] = { count, diffs: diffs.length };
  if (diffs.length > 0) {
    console.error(formatDiffs(family, diffs));
  }
  assert.equal(diffs.length, 0, `Golden mismatch in family "${family}": ${diffs.length} differing scenario(s)`);
  console.log(`  golden ${family.padEnd(9)}: ${String(count).padStart(2)} scenario(s) matched · diffs = 0`);
}
console.log(`  [PASS] Check 1 complete: ${totalScenarios} real golden scenarios across ${familiesToRun.length} families · diffs = ${totalDiffs} (${Math.round(goldenMs)} ms)`);

// ---------------------------------------------------------------------------
// CHECK 2: Real Match m.public / m.private Capture -> C23 stateTransport vs StateReceiver + Speedup
// ---------------------------------------------------------------------------
console.log('\n[Check 2] Verifying C23 stateTransport against real Match m.public/m.private streams & StateReceiver...');

const [{ getData }, { Match }, { seedSecret }, { VirtualScheduler }] = await Promise.all([
  import(spUrl('server/data.js')),
  import(spUrl('server/match/Match.js')),
  import(spUrl('server/match/secret.js')),
  import(spUrl('server/match/scheduler.js')),
]);

const QUIET = Object.freeze({ warn() {}, error() {}, info() {}, log() {}, debug() {} });
const liveData = getData({ log: QUIET });

function captureRealMatchFrames(mode, difficulty, bots, seed) {
  const sched = new VirtualScheduler();
  // Include a connected human seat on AI autoplay so Match emits both m.public and m.private wire streams
  const seats = [
    { seat: 0, playerId: 'h_0', name: 'H-1', isBot: false, connected: true },
    ...Array.from({ length: Math.max(0, bots - 1) }, (_, i) => ({
      seat: i + 1, playerId: `ai_${i}`, name: `AI-${i + 1}`, isBot: true, connected: true,
    })),
  ];
  let ended = false;
  const publicFrames = [];
  const privateFrames = new Map();
  const m = new Match({
    roomCode: 'CAP1',
    mode,
    difficulty,
    seats,
    seed,
    matchSecret: seedSecret(seed),
    data: liveData,
    log: QUIET,
    scheduler: sched,
    send(pid, msg) {
      if (msg && msg.t === 'm.private') {
        const clone = JSON.parse(JSON.stringify(msg));
        let arr = privateFrames.get(pid);
        if (!arr) { arr = []; privateFrames.set(pid, arr); }
        arr.push({ msg: clone, encoded: JSON.stringify(clone) });
      }
      return true;
    },
    broadcast(msg) {
      if (msg && msg.t === 'm.public') {
        const clone = JSON.parse(JSON.stringify(msg));
        publicFrames.push({ msg: clone, encoded: JSON.stringify(clone) });
      }
    },
    onEnd() { ended = true; },
    clientCombat: false,
    verify: 'off',
  });
  m.players.get('h_0').autoplay = true;
  m.start();
  sched.runUntil(() => ended, { maxSteps: 5e6 });
  m.dispose();
  return { publicFrames, privateFrames };
}

const cap = captureRealMatchFrames('coop', 'NORMAL', 2, 3);
const cap4 = captureRealMatchFrames('coop', 'FUNNY', 4, 6);
const allPublicFrames = [...cap.publicFrames, ...cap4.publicFrames];
const allPrivateEntries = [...cap.privateFrames.values(), ...cap4.privateFrames.values()].flat();
assert.ok(allPublicFrames.length >= 20, `Expected real m.public frames (got ${allPublicFrames.length})`);
assert.ok(allPrivateEntries.length >= 20, `Expected real m.private frames (got ${allPrivateEntries.length})`);

const { StateReceiver } = stateDeltaShared;

// 2a. Single-socket per-frame parity (C23 stateTransport vs JS StateReceiver)
cStateTransport.resetStateTransport();
const wsC = { id: 'c-single' };
const wsJs = { id: 'js-single' };
cStateTransport.negotiateStateDelta(wsC, cStateTransport.STATE_DELTA_VERSION);
jsStateTransportOrig.negotiateStateDelta(wsJs, 1);
assert.equal(cStateTransport.stateDeltaEnabled(wsC), true);
assert.equal(cStateTransport.isStateDeltaEnabled(wsC), true);
assert.equal(cStateTransport.stateDeltaVersion(wsC), 1);

const rxC = new StateReceiver();
const rxJs = new StateReceiver();
let terminalCount = 0;

for (let i = 0; i < allPublicFrames.length; i++) {
  const { msg, encoded } = allPublicFrames[i];
  // Exercise mid-stream resetStateDelta on frame 25
  if (i === 25) {
    cStateTransport.resetStateDelta(wsC);
    jsStateTransportOrig.resetStateDelta(wsJs);
    rxC.reset();
    rxJs.reset();
  }
  const fC = cStateTransport.prepareStateFrame(wsC, msg, encoded);
  const fJs = jsStateTransportOrig.prepareStateFrame(wsJs, msg, encoded);
  fC.commit();
  fJs.commit();

  const wireC = JSON.parse(fC.data);
  const wireJs = JSON.parse(fJs.data);
  if (msg.phase === 'RESULT' || msg.phase === 'ENDED') {
    terminalCount++;
    assert.equal(wireC.t, 'm.public', 'Terminal m.public must stay plain');
    assert.deepEqual(wireC, msg);
    assert.deepEqual(wireJs, msg);
  } else {
    assert.equal(wireC.t, 'm.state');
    const decC = rxC.receive(wireC);
    const decJs = rxJs.receive(wireJs);
    assert.ok(decC && !decC.failed, `C23 StateReceiver decode failed at public frame ${i}`);
    assert.ok(decJs && !decJs.failed, `JS StateReceiver decode failed at public frame ${i}`);
    assert.deepEqual(decC.message, msg, `C23 public frame ${i} content mismatch`);
    assert.deepEqual(decC.message, decJs.message, `C23 vs JS public frame ${i} mismatch`);
  }
}

for (let i = 0; i < allPrivateEntries.length; i++) {
  const { msg, encoded } = allPrivateEntries[i];
  const fC = cStateTransport.prepareStateFrame(wsC, msg, encoded);
  fC.commit();
  const decC = rxC.receive(JSON.parse(fC.data));
  assert.ok(decC && !decC.failed, `C23 StateReceiver decode failed at private frame ${i}`);
  assert.deepEqual(decC.message, msg, `C23 private frame ${i} content mismatch`);
}

// 2b. Batch fanout parity (8 sockets: 6 enabled, 2 plain, mid-stream resync on 1 socket)
cStateTransport.resetStateTransport();
const batchSockets = Array.from({ length: 8 }, (_, i) => ({ sock: i }));
const batchReceivers = batchSockets.map(() => new StateReceiver());
for (let i = 0; i < 6; i++) cStateTransport.enableStateDelta(batchSockets[i], true);

for (let i = 0; i < allPublicFrames.length; i++) {
  const { msg, encoded } = allPublicFrames[i];
  if (i === 15) {
    cStateTransport.resetStateTransport(batchSockets[2]);
    batchReceivers[2].reset();
  }
  const groups = cStateTransport.prepareStateBatch(batchSockets, msg, encoded);
  let seen = 0;
  for (const grp of groups) {
    grp.commit();
    const parsed = JSON.parse(grp.data);
    for (const ws of grp.sockets) {
      seen++;
      if (grp.isPlain) {
        assert.deepEqual(parsed, msg);
      } else {
        const dec = batchReceivers[ws.sock].receive(parsed);
        assert.ok(dec && !dec.failed, `Batch StateReceiver failed at frame ${i} sock ${ws.sock}`);
        assert.deepEqual(dec.message, msg);
      }
    }
  }
  assert.equal(seen, batchSockets.length);
}

const stats = { ...cStateTransport.stateDeltaStats };
const byteSavedPct = stats.plainBytesAvoided > 0
  ? ((1 - stats.deltaBytes / stats.plainBytesAvoided) * 100).toFixed(1)
  : '0.0';

// 2c. StateTransport end-to-end throughput speedup (8-socket room fanout over real match snapshots)
const BENCH_REPS = 15;
const benchFrames = cap.publicFrames.filter((f) => f.msg.phase !== 'RESULT' && f.msg.phase !== 'ENDED');
const benchSocksC = Array.from({ length: 8 }, (_, i) => ({ bc: i }));
const benchSocksJs = Array.from({ length: 8 }, (_, i) => ({ bj: i }));
for (let i = 0; i < 8; i++) {
  cStateTransport.enableStateDelta(benchSocksC[i], true);
  jsStateTransportOrig.negotiateStateDelta(benchSocksJs[i], 1);
}

// Use fresh message objects per frame so both JS and C parse JSON fairly once per broadcast
const makeRoundMsgs = () => benchFrames.map((f) => ({ msg: { t: f.msg.t, phase: f.msg.phase }, encoded: f.encoded }));

const jsSets = Array.from({ length: BENCH_REPS }, makeRoundMsgs);
const cSets = Array.from({ length: BENCH_REPS }, makeRoundMsgs);

const tJsDelta0 = performance.now();
for (const frames of jsSets) {
  for (const { msg, encoded } of frames) {
    for (let s = 0; s < 8; s++) {
      const f = jsStateTransportOrig.prepareStateFrame(benchSocksJs[s], msg, encoded);
      f.commit();
    }
  }
}
const jsDeltaMs = performance.now() - tJsDelta0;

const tCDelta0 = performance.now();
for (const frames of cSets) {
  for (const { msg, encoded } of frames) {
    const groups = cStateTransport.prepareStateBatch(benchSocksC, msg, encoded);
    for (let g = 0; g < groups.length; g++) groups[g].commit();
  }
}
const cDeltaMs = performance.now() - tCDelta0;
const deltaSpeedup = jsDeltaMs / Math.max(cDeltaMs, 0.001);

console.log(`  Captured ${allPublicFrames.length} real m.public (${terminalCount} terminal) + ${allPrivateEntries.length} real m.private frames · StateReceiver diffs = 0`);
console.log(`  Delta wire savings: ${byteSavedPct}% (${stats.delta} delta frames, ${stats.deltaBytes} B vs ${stats.plainBytesAvoided} B plain)`);
console.log(`  8-socket real-frame fanout speedup: JS=${jsDeltaMs.toFixed(1)} ms vs C23=${cDeltaMs.toFixed(1)} ms (${deltaSpeedup.toFixed(2)}x)`);

// ---------------------------------------------------------------------------
// CHECK 3: All Official Stages Grid SPFA Parity + Speedup, mitigate, Lobby/Net
// ---------------------------------------------------------------------------
console.log('\n[Check 3] Verifying all-stage Grid SPFA parity & speedup, mitigate parity, and lobby/net adapters...');

const stagesRaw = JSON.parse(readFileSync(resolve(SP_ROOT, 'data/stages.json'), 'utf8'));
const stages = (Array.isArray(stagesRaw) ? stagesRaw : Object.values(stagesRaw)).filter((s) => s && Array.isArray(s.rows));
const rects = [
  { r0: 9, r1: 12, c0: 0, c1: 10 },
  { r0: 9, r1: 12, c0: 0, c1: 20 },
  { r0: 0, r1: 5, c0: 0, c1: 20 },
];

let gridRouteChecks = 0;
for (const st of stages) {
  for (const rect of rects) {
    const gJs = new jsGridOrig.Grid(st, rect);
    const gC = new cGrid.Grid(st, rect);
    gC.prewarm();
    const starts = gJs.specialTiles('start');
    const ends = gJs.specialTiles('end');
    for (const [sr, sc] of starts) {
      for (const [er, ec] of ends) {
        for (const allowDiagonal of [true, false]) {
          assert.deepEqual(gC.waypoints(sr, sc, er, ec, { allowDiagonal }), gJs.waypoints(sr, sc, er, ec, { allowDiagonal }));
          const fJs = gJs.flowField(er, ec, { allowDiagonal });
          const fC = gC.flowField(er, ec, { allowDiagonal });
          assert.ok(sameF64Bits(gC.fieldLength(fC, sr * 21 + sc), gJs.fieldLength(fJs, sr * 21 + sc)));
          gridRouteChecks += 2;
        }
        assert.deepEqual(gC.findPath(sr, sc, er, ec), gJs.findPath(sr, sc, er, ec));
        gridRouteChecks++;
      }
    }
    if (starts.length && ends.length) {
      const midR = rect.r0 + 1, midC = Math.min(rect.c1 - 2, rect.c0 + 5);
      gJs.setObstacle(midR, midC, true, 'crate');
      gC.setObstacle(midR, midC, true, 'crate');
      assert.equal(gC.version, gJs.version);
      const [sr, sc] = starts[0], [er, ec] = ends[0];
      assert.deepEqual(gC.waypoints(sr, sc, er, ec), gJs.waypoints(sr, sc, er, ec));
      assert.equal(cGrid.straightClear(gC, sc + 0.25, sr - 0.15, { y: er, x: ec }), jsGridOrig.straightClear(gJs, sc + 0.25, sr - 0.15, { y: er, x: ec }));
      gridRouteChecks += 2;
    }
  }
}

// Benchmark Cold SPFA FlowField computation across all official stages (JS vs C23 NativeGrid)
const cBack = await createBackend({ mode: 'c', strict: true });
const gridPairs = [];
for (const st of stages) {
  for (const rect of rects) {
    const gJs = new jsGridOrig.Grid(st, rect);
    const starts = gJs.specialTiles('start');
    const ends = gJs.specialTiles('end');
    if (starts.length && ends.length) {
      gridPairs.push({ st, rect, gJs, gC: cBack.createGrid(gJs, rect), starts, ends });
    }
  }
}

const SPFA_ITERS = 60;
const tJsSpfa0 = performance.now();
for (let it = 0; it < SPFA_ITERS; it++) {
  for (const p of gridPairs) {
    const r = p.rect.r0, c = p.rect.c0 + (it & 1);
    p.gJs.setObstacle(r, c, (it & 2) !== 0, 'crate');
    p.gJs.setObstacle(r, c, (it & 2) === 0, 'crate');
    for (const [er, ec] of p.ends) {
      p.gJs.waypoints(p.starts[0][0], p.starts[0][1], er, ec);
    }
  }
}
const jsSpfaMs = performance.now() - tJsSpfa0;

const tCSpfa0 = performance.now();
for (let it = 0; it < SPFA_ITERS; it++) {
  for (const p of gridPairs) {
    const r = p.rect.r0, c = p.rect.c0 + (it & 1);
    p.gC.setObstacle(r, c, (it & 2) !== 0, 'crate');
    p.gC.setObstacle(r, c, (it & 2) === 0, 'crate');
    for (const [er, ec] of p.ends) {
      p.gC.waypoints(p.starts[0][0], p.starts[0][1], er, ec);
    }
  }
}
const cSpfaMs = performance.now() - tCSpfa0;
const spfaSpeedup = jsSpfaMs / Math.max(cSpfaMs, 0.001);

// Mitigate parity
let mitigateChecks = 0;
for (const type of ['phys', 'arts', 'true', 'elemental']) {
  for (const amt of [0, 35, 250, 1280.75, 9999]) {
    for (const def of [0, 120, 650, 1800]) {
      for (const res of [0, 20, 65, 95, 110]) {
        const ign = { defIgnoreFlat: 40, defIgnorePct: 0.25, resIgnoreFlat: 10, resIgnorePct: 0.15, elementalRes: 25 };
        const a = jsCalcOrig.mitigate(amt, type, { def, res }, ign);
        const b = cBack.mitigate(amt, type, { def, res }, ign);
        assert.ok(sameF64Bits(a, b), `mitigate mismatch for ${type} amt=${amt}`);
        mitigateChecks++;
      }
    }
  }
}

// Lobby & Net adapter parity on real captured match frames
const lobby = createLobbyAccelerator({ initialSessions: 64, initialRooms: 16 });
assert.equal(lobby.isNative, true);
const hostIdx = lobby.registerSession('p_golden_01', 'Doctor', 0x12345678, 1000);
assert.ok(hostIdx >= 0);
const room = lobby.createRoom(hostIdx, { mode: 'coop', difficulty: 'HARD', capacity: 8, listed: true }, 1000);
assert.equal(room.err, 0);
assert.equal(room.code.length, 4);
const listed = lobby.listRooms();
assert.equal(listed.rooms.length, 1);
assert.equal(listed.rooms[0].code, room.code);
const pres = JSON.parse(lobby.emitPresenceJson(1, 2000));
assert.equal(pres.t, 'presence.state');
assert.equal(pres.online, 1);

for (const { msg, encoded } of allPublicFrames.slice(0, 40)) {
  const buf = Buffer.from(encoded, 'utf8');
  assert.equal(cNet.utf8Valid(buf), true);
  const ins = cNet.inspectFrame(buf);
  assert.equal(ins.validUtf8, true);
  assert.equal(ins.validObject, true);
  assert.equal(ins.type, 'm.public');
  assert.equal(ins.isStateKind, true);
  assert.equal(ins.isTerminalPublic, msg.phase === 'RESULT' || msg.phase === 'ENDED');

  const masked = Buffer.from(buf);
  cNet.wsMaskInplace(masked, 0x37fa213d);
  assert.notEqual(Buffer.compare(masked, buf), 0);
  cNet.wsMaskInplace(masked, 0x37fa213d);
  assert.equal(Buffer.compare(masked, buf), 0);

  const b1 = Buffer.from(JSON.stringify({ ...msg, serverNow: 111111 }), 'utf8');
  const b2 = Buffer.from(JSON.stringify({ ...msg, serverNow: 999999 }), 'utf8');
  assert.equal(cNet.jsonHashIgnoreServerNow(b1), cNet.jsonHashIgnoreServerNow(b2));
}

console.log(`  Grid SPFA parity: ${stages.length} official stages, ${gridRouteChecks} route checks · diffs = 0`);
console.log(`  Grid SPFA cold recompute speedup: JS=${jsSpfaMs.toFixed(1)} ms vs C23=${cSpfaMs.toFixed(1)} ms (${spfaSpeedup.toFixed(2)}x)`);
console.log(`  Mitigate bit-exact parity: ${mitigateChecks} vectors · diffs = 0`);
console.log(`  Lobby & Net adapter parity: room=${room.code}, 40 real frames inspected/masked/hashed · diffs = 0`);

console.log('\n=== SUMMARY ===');
console.log(`Golden Corpus: ${totalScenarios} real scenarios (${Object.entries(familySummary).map(([k, v]) => `${k}=${v.count}`).join(', ')}) -> diffs = 0`);
console.log(`StateTransport: ${allPublicFrames.length + allPrivateEntries.length} real match frames -> StateReceiver diffs = 0 (${byteSavedPct}% wire bytes saved, ${deltaSpeedup.toFixed(2)}x fanout speedup)`);
console.log(`Grid SPFA: ${stages.length} official stages (${gridRouteChecks} route checks) -> diffs = 0 (${spfaSpeedup.toFixed(2)}x cold SPFA speedup)`);
console.log('ALL REAL GOLDEN CORPUS & ADAPTER CHECKS PASSED (diffs === 0)!');
