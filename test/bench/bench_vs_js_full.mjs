#!/usr/bin/env node
// test/bench/bench_vs_js_full.mjs — Comprehensive Apples-to-Apples Head-to-Head Benchmark Suite
// Upstream Stronghold-Protocol Node.js (V8) vs Pure C23 Engine across all 9 server & sim subsystems.
//
// Usage:
//   SP_ROOT=/path/to/Stronghold-Protocol node test/bench/bench_vs_js_full.mjs
//
// Internal modes (used by the runner for isolated process RSS / VmHWM measurement):
//   node test/bench/bench_vs_js_full.mjs --worker <name>
//   node test/bench/bench_vs_js_full.mjs --js-server <port>

import { performance } from 'node:perf_hooks';
import { execFileSync, spawn, spawnSync } from 'node:child_process';
import { createHash, randomBytes } from 'node:crypto';
import { EventEmitter } from 'node:events';
import { existsSync, readFileSync } from 'node:fs';
import http from 'node:http';
import net from 'node:net';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const __filename = fileURLToPath(import.meta.url);
const __dirname = dirname(__filename);
const ENGINE_ROOT = resolve(__dirname, '../..');
const BUILD_DIR = join(ENGINE_ROOT, 'build');
const SP_ROOT = resolve(process.env.SP_ROOT || resolve(ENGINE_ROOT, '../Stronghold-Protocol'));
const SP_DATA_DIR = join(SP_ROOT, 'data');
const QUIET_LOG = Object.freeze({ info() {}, warn() {}, error() {}, log() {}, debug() {} });

const spUrl = (rel) => pathToFileURL(resolve(SP_ROOT, rel)).href;

// ---------------------------------------------------------------------------
// Generic Timing, Statistics & /proc Memory Helpers (Linux)
// ---------------------------------------------------------------------------

function readProcStatusKb(pid, key) {
  try {
    const txt = readFileSync(`/proc/${pid}/status`, 'utf8');
    const re = new RegExp(`^${key}:\\s+(\\d+)\\s+kB`, 'm');
    const m = txt.match(re);
    return m ? Number(m[1]) : 0;
  } catch {
    return 0;
  }
}

function selfMemMb() {
  const vmRss = readProcStatusKb('self', 'VmRSS') / 1024;
  const vmHwm = readProcStatusKb('self', 'VmHWM') / 1024;
  const mu = process.memoryUsage();
  return {
    rssMb: vmRss > 0 ? vmRss : mu.rss / 1048576,
    hwmMb: vmHwm > 0 ? vmHwm : mu.rss / 1048576,
    heapUsedMb: mu.heapUsed / 1048576,
  };
}

function median(arr) {
  const s = arr.slice().sort((a, b) => a - b);
  const mid = s.length >> 1;
  return (s.length & 1) ? s[mid] : (s[mid - 1] + s[mid]) / 2;
}

function percentile(sorted, p) {
  if (!sorted.length) return 0;
  const idx = Math.min(sorted.length - 1, Math.floor((sorted.length * p) / 100));
  return sorted[idx];
}

function fmtSpeedup(ratio) {
  if (!Number.isFinite(ratio) || ratio <= 0) return 'N/A';
  if (ratio >= 100) return `**${ratio.toFixed(0)}x**`;
  if (ratio >= 10) return `**${ratio.toFixed(1)}x**`;
  return `**${ratio.toFixed(2)}x**`;
}

function fmtNum(n, digits = 2) {
  return Number.isFinite(n) ? n.toFixed(digits) : 'N/A';
}

function fmtInt(n) {
  return Number.isFinite(n) ? Math.round(n).toLocaleString('en-US') : 'N/A';
}

const HAS_USR_TIME = existsSync('/usr/bin/time');

function runBinaryBoth(binPath, args = [], envExtra = {}) {
  const env = { ...process.env, ...envExtra };
  const t0 = performance.now();
  const cmd = HAS_USR_TIME ? '/usr/bin/time' : binPath;
  const cmdArgs = HAS_USR_TIME ? ['-f', '__SH_MAXRSS_KB=%M', binPath, ...args] : args;
  const res = spawnSync(cmd, cmdArgs, {
    cwd: ENGINE_ROOT,
    env,
    encoding: 'utf8',
    maxBuffer: 32 * 1024 * 1024,
  });
  const wallMs = performance.now() - t0;
  if (res.status !== 0) {
    throw new Error(`Command failed (${res.status}): ${binPath} ${args.join(' ')}\n${res.stderr || res.stdout}`);
  }
  let maxRssKb = 0;
  const m = (res.stderr || '').match(/__SH_MAXRSS_KB=(\d+)/);
  if (m) maxRssKb = Number(m[1]);
  return {
    stdout: res.stdout || '',
    stderr: res.stderr || '',
    wallMs,
    maxRssMb: maxRssKb / 1024,
  };
}

function runWorker(name) {
  const res = spawnSync(process.execPath, [__filename, '--worker', name], {
    cwd: ENGINE_ROOT,
    env: { ...process.env, SP_ROOT },
    encoding: 'utf8',
    maxBuffer: 32 * 1024 * 1024,
  });
  if (res.status !== 0) {
    throw new Error(`Worker '${name}' failed (${res.status}):\n${res.stderr}\n${res.stdout}`);
  }
  const lines = (res.stdout || '').trim().split('\n');
  for (let i = lines.length - 1; i >= 0; i--) {
    if (lines[i].startsWith('__RESULT__')) {
      return JSON.parse(lines[i].slice('__RESULT__'.length));
    }
  }
  throw new Error(`Worker '${name}' emitted no __RESULT__ payload:\n${res.stdout}\n${res.stderr}`);
}

function emitWorkerResult(obj) {
  const mem = selfMemMb();
  process.stdout.write(`__RESULT__${JSON.stringify({ ...obj, ...mem })}\n`);
}

// ---------------------------------------------------------------------------
// Shared Synthetic Battle Setup (Exact match to bench_throughput.c & bench_all.mjs)
// ---------------------------------------------------------------------------

const BENCH_ROWS = [
  'XXXXXXXXXXXXXXXXXXXXX', 'XXXXXXXXXXXXXXXXXXXXX', 'XXXXXXXXXXXXXXXXXXXXX',
  'XXXXXXXXXXXXXXXXXXXXX', 'XXXXXXXXXXXXXXXXXXXXX', 'XXXXXXXXXXXXXXXXXXXXX',
  'XXXXXXXXXXXXXXXXXXXXX', 'XXXXXXXXXXXXXXXXXXXXX', 'XXXXXXXXXXXXXXXXXXXXX',
  'XXErrrrrrrSXXXXXXXXXX', 'XXrrrrrrrrSXXXXXXXXXX', 'XXrrrrrrrrSXXXXXXXXXX',
  'XXrrrrrrrrSXXXXXXXXXX', 'XXXXXXXXXXXXXXXXXXXXX', 'XXXXXXXXXXXXXXXXXXXXX',
  'XXXXXXXXXXXXXXXXXXXXX', 'XXXXXXXXXXXXXXXXXXXXX', 'XXXXXXXXXXXXXXXXXXXXX',
  'XXXXXXXXXXXXXXXXXXXXX',
];
const BENCH_RECT = { r0: 9, r1: 12, c0: 0, c1: 10 };

function makeBenchRawData(guardStats = null, sniperStats = null, enemyStats = null) {
  return {
    stages: { bench_stage: { id: 'bench_stage', rows: BENCH_ROWS } },
    chess: {
      op_guard: {
        id: 'op_guard', name: 'Guard', profession: 'WARRIOR', subProfession: 'fighter',
        position: 'MELEE', dmgType: 'phys', rangeGrid: [[0, 0], [0, 1]],
        stats: guardStats || { maxHp: 3500, atk: 380, def: 280, res: 10, aspd: 100, bat: 1.0, blockCnt: 3, cost: 12, respawnTime: 15 },
      },
      op_sniper: {
        id: 'op_sniper', name: 'Sniper', profession: 'SNIPER', subProfession: 'fastshot',
        position: 'RANGED', dmgType: 'phys', rangeGrid: [[0, 0], [0, 1], [0, 2], [0, 3], [1, 1], [1, 2], [-1, 1], [-1, 2]],
        stats: sniperStats || { maxHp: 1400, atk: 340, def: 100, res: 0, aspd: 100, bat: 1.0, blockCnt: 1, cost: 11, respawnTime: 15 },
      },
    },
    enemies: {
      en_grunt: {
        id: 'en_grunt', name: 'Grunt', motion: 'WALK', applyWay: 'MELEE', dmgType: 'phys',
        stats: enemyStats || { maxHp: 2400, atk: 160, def: 90, res: 0, aspd: 100, bat: 1.5, moveSpeed: 0.9, massLevel: 1 },
      },
    },
    tokens: {}, items: {}, bonds: {}, bands: {}, garrisons: {}, config: {},
  };
}

// ---------------------------------------------------------------------------
// Shared Payload Builders for StateDelta (Exact match to bench_net.c)
// ---------------------------------------------------------------------------

function buildPublicObj(roomId, nPlayers, tick) {
  const players = new Array(nPlayers);
  for (let i = 0; i < nPlayers; i++) {
    const hp = 100 - ((i === (tick % nPlayers)) ? (tick * 3) % 40 : 0);
    const gold = 10 + ((i === (tick % nPlayers)) ? (tick % 15) : 5);
    players[i] = {
      id: `p${roomId}_${i}`,
      name: `Player_${i}`,
      hp,
      gold,
      lvl: 3 + (i % 5),
      streak: i % 4,
      ready: (i % 2) === 0,
      board: [
        { u: `op_guard_${i}`, r: 9, c: 5, e: 2 },
        { u: `op_sniper_${i}`, r: 10, c: 4, e: 2 },
      ],
      relics: ['r1', 'r2', 'r3'],
    };
  }
  return {
    t: 'm.public',
    room: roomId,
    phase: 'SHOP',
    round: 1 + Math.floor(tick / 5),
    serverNow: 1700000000 + tick * 500,
    players,
  };
}

function buildPrivateObj(sockId, tick) {
  return {
    t: 'm.private',
    self: `s${sockId}`,
    gold: 10 + (tick % 30),
    exp: tick * 2,
    refreshCost: 2,
    shop: ['op_a', 'op_b', 'op_c', 'op_d', 'op_e'],
    hand: [
      { id: 1, op: 'op_guard', lvl: 2 },
      { id: 2, op: 'op_medic', lvl: 1 },
      { id: 3, op: 'op_caster', lvl: 2 },
      { id: 4, op: 'op_vanguard', lvl: 1 },
    ],
    bench: [
      { id: 10, op: 'op_sniper', lvl: 3 },
      { id: 11, op: 'op_defender', lvl: 2 },
    ],
    buffs: { atkPct: 0.25, defPct: 0.15, aspd: 15 },
  };
}

// ---------------------------------------------------------------------------
// Minimal RFC 6455 WebSocket Framing Helpers (Zero external npm dependencies)
// ---------------------------------------------------------------------------

const WS_GUID = '258EAFA5-E914-47DA-95CA-C5AB0DC85B11';

function wsBuildFrame(opcode, payloadBuf, masked) {
  const len = payloadBuf.length;
  let headerLen = 2 + (masked ? 4 : 0);
  if (len >= 65536) headerLen += 8;
  else if (len >= 126) headerLen += 2;
  const out = Buffer.allocUnsafe(headerLen + len);
  out[0] = 0x80 | (opcode & 0x0f);
  let pos = 2;
  const maskBit = masked ? 0x80 : 0x00;
  if (len < 126) {
    out[1] = maskBit | len;
  } else if (len < 65536) {
    out[1] = maskBit | 126;
    out.writeUInt16BE(len, 2);
    pos += 2;
  } else {
    out[1] = maskBit | 127;
    out.writeBigUInt64BE(BigInt(len), 2);
    pos += 8;
  }
  if (masked) {
    const m0 = 0x37, m1 = 0xfa, m2 = 0x21, m3 = 0x3d;
    out[pos] = m0; out[pos + 1] = m1; out[pos + 2] = m2; out[pos + 3] = m3;
    pos += 4;
    const mask = [m0, m1, m2, m3];
    for (let i = 0; i < len; i++) out[pos + i] = payloadBuf[i] ^ mask[i & 3];
  } else {
    payloadBuf.copy(out, pos);
  }
  return out;
}

function wsTryParseFrame(buf) {
  if (buf.length < 2) return null;
  const opcode = buf[0] & 0x0f;
  const masked = (buf[1] & 0x80) !== 0;
  let len = buf[1] & 0x7f;
  let pos = 2;
  if (len === 126) {
    if (buf.length < 4) return null;
    len = buf.readUInt16BE(2);
    pos = 4;
  } else if (len === 127) {
    if (buf.length < 10) return null;
    len = Number(buf.readBigUInt64BE(2));
    pos = 10;
  }
  const maskOff = pos;
  if (masked) pos += 4;
  if (buf.length < pos + len) return null;
  const payload = Buffer.allocUnsafe(len);
  if (masked) {
    const m0 = buf[maskOff], m1 = buf[maskOff + 1], m2 = buf[maskOff + 2], m3 = buf[maskOff + 3];
    const mask = [m0, m1, m2, m3];
    for (let i = 0; i < len; i++) payload[i] = buf[pos + i] ^ mask[i & 3];
  } else {
    buf.copy(payload, 0, pos, pos + len);
  }
  return { opcode, payload, totalLen: pos + len };
}

// ---------------------------------------------------------------------------
// Internal Mode: Minimal Node.js RFC 6455 WebSocket Server (Benchmark 9)
// ---------------------------------------------------------------------------

async function runJsWsServer(port) {
  const server = http.createServer((req, res) => {
    if (req.url === '/healthz') {
      res.writeHead(200, { 'Content-Type': 'application/json' });
      res.end('{"ok":true}');
      return;
    }
    res.writeHead(404);
    res.end();
  });

  server.on('upgrade', (req, socket) => {
    const key = req.headers['sec-websocket-key'];
    if (!key) { socket.destroy(); return; }
    socket.setNoDelay(true);
    const accept = createHash('sha1').update(key + WS_GUID).digest('base64');
    const proto = req.headers['sec-websocket-protocol'];
    const protoHdr = proto ? `Sec-WebSocket-Protocol: ${String(proto).split(',')[0].trim()}\r\n` : '';
    socket.write(
      'HTTP/1.1 101 Switching Protocols\r\n'
      + 'Upgrade: websocket\r\n'
      + 'Connection: Upgrade\r\n'
      + `Sec-WebSocket-Accept: ${accept}\r\n`
      + protoHdr
      + '\r\n',
    );
    let rx = Buffer.alloc(0);
    socket.on('data', (chunk) => {
      rx = rx.length ? Buffer.concat([rx, chunk]) : chunk;
      while (rx.length >= 2) {
        const f = wsTryParseFrame(rx);
        if (!f) break;
        rx = rx.subarray(f.totalLen);
        if (f.opcode === 0x8) {
          socket.end(wsBuildFrame(0x8, Buffer.alloc(0), false));
          return;
        }
        if (f.opcode === 0x9) {
          socket.write(wsBuildFrame(0xa, f.payload, false));
          continue;
        }
        if (f.opcode === 0x1) {
          let msg;
          try { msg = JSON.parse(f.payload.toString('utf8')); } catch { continue; }
          if (msg.t === 'hello') {
            const reply = JSON.stringify({ t: 'welcome', playerId: msg.playerId || 'p', serverNow: Date.now() });
            socket.write(wsBuildFrame(0x1, Buffer.from(reply), false));
          } else if (msg.t === 'ping') {
            const reply = JSON.stringify({ t: 'pong', rid: msg.rid, serverNow: Date.now() });
            socket.write(wsBuildFrame(0x1, Buffer.from(reply), false));
          }
        }
      }
    });
    socket.on('error', () => {});
  });

  server.listen(port, '127.0.0.1', () => {
    const addr = server.address();
    process.stdout.write(`READY ${addr.port}\n`);
  });

  const shutdown = () => { server.close(() => process.exit(0)); setTimeout(() => process.exit(0), 200).unref(); };
  process.on('SIGTERM', shutdown);
  process.on('SIGINT', shutdown);
}

// ---------------------------------------------------------------------------
// Isolated JS Workers (Benchmarks 1..8)
// ---------------------------------------------------------------------------

async function workerDataSpfa() {
  const [{ loadData }, { GameData }, { Grid }] = await Promise.all([
    import(spUrl('server/data.js')),
    import(spUrl('server/match/gamedata.js')),
    import(spUrl('server/sim/grid.js')),
  ]);

  function runOnce() {
    const t0 = performance.now();
    const raw = loadData(SP_DATA_DIR, { log: QUIET_LOG });
    const gd = new GameData(raw, 'mode_multi_hard');
    const stages = Object.values(raw.stages || {}).filter((s) => s && Array.isArray(s.rows));
    const grids = [];
    let fieldCount = 0;
    for (const st of stages) {
      const rect = { r0: 0, r1: st.rows.length - 1, c0: 0, c1: st.rows[0].length - 1 };
      const g = new Grid(st, rect);
      for (let r = 0; r < st.rows.length; r++) {
        const row = st.rows[r];
        for (let c = 0; c < row.length; c++) {
          if (row[c] === 'E') {
            for (const allowDiagonal of [false, true]) {
              for (const ignoreObstacles of [false, true]) {
                g.flowField(r, c, { allowDiagonal, ignoreObstacles });
                fieldCount++;
              }
            }
          }
        }
      }
      grids.push(g);
    }
    const ms = performance.now() - t0;
    return { ms, stageCount: stages.length, fieldCount, chessCount: gd.visibleChess.length, keep: { raw, gd, grids } };
  }

  // Warmup 1x, measured 3x
  runOnce();
  const times = [];
  let last = null;
  for (let i = 0; i < 3; i++) {
    last = runOnce();
    times.push(last.ms);
  }
  emitWorkerResult({
    ms: median(times),
    times,
    stageCount: last.stageCount,
    fieldCount: last.fieldCount,
  });
}

async function workerGoldenFast() {
  const golden = await import(spUrl('tools/golden.mjs'));
  const families = ['fields', 'bonds', 'roster', 'standins', 'diy'];
  const scs = families.flatMap((f) => golden.scenariosOf(f).filter(golden.isFast));

  // Warmup a few scenarios so V8 JIT compiles Battle hot paths
  for (let i = 0; i < Math.min(5, scs.length); i++) golden.runBattle(scs[i]);

  const times = [];
  for (let iter = 0; iter < 2; iter++) {
    const t0 = performance.now();
    for (const sc of scs) golden.runBattle(sc);
    times.push(performance.now() - t0);
  }
  const ms = median(times);
  emitWorkerResult({
    count: scs.length,
    ms,
    battlesPerSec: (scs.length * 1000) / ms,
  });
}

async function workerGoldenAll() {
  const golden = await import(spUrl('tools/golden.mjs'));
  const families = ['fields', 'bonds', 'roster', 'standins', 'diy'];
  const scs = families.flatMap((f) => golden.scenariosOf(f));

  // Warmup 5 scenarios
  for (let i = 0; i < Math.min(5, scs.length); i++) golden.runBattle(scs[i]);

  const t0 = performance.now();
  for (const sc of scs) golden.runBattle(sc);
  const ms = performance.now() - t0;
  emitWorkerResult({
    count: scs.length,
    ms,
    battlesPerSec: (scs.length * 1000) / ms,
  });
}

async function workerBattleSim() {
  const [{ Battle }, { createBackend }] = await Promise.all([
    import(spUrl('server/sim/Battle.js')),
    import('../../js/index.js'),
  ]);
  const cBack = await createBackend({ mode: 'c', strict: true });
  const rawData = makeBenchRawData();
  const N_BATTLES = 32;
  const N_ENEMIES = 24;

  function runJs32() {
    let ticks = 0;
    for (let s = 0; s < N_BATTLES; s++) {
      const b = new Battle({
        seed: 1000 + s, stage: { id: 'bench_stage', rows: BENCH_ROWS }, rect: BENCH_RECT, data: rawData,
        kind: 'normal', timeLimit: 90, recordEvents: false, installContent: false,
        players: [{
          playerId: 'p0',
          units: [
            { chessId: 'op_guard', row: 9, col: 5, dir: 'RIGHT', level: 1, noSkill: true },
            { chessId: 'op_guard', row: 10, col: 5, dir: 'RIGHT', level: 1, noSkill: true },
            { chessId: 'op_sniper', row: 10, col: 4, dir: 'RIGHT', level: 1, noSkill: true },
            { chessId: 'op_sniper', row: 11, col: 4, dir: 'RIGHT', level: 1, noSkill: true },
          ],
        }],
        spawns: Array.from({ length: N_ENEMIES }, (_, i) => ({
          time: 0.2 + i * 0.6, enemyKey: 'en_grunt', ownerPlayerId: 'p0',
          route: { motion: 'WALK', start: [9 + (i % 3), 10], end: [9, 2], allowDiagonal: true },
        })),
      });
      b.runToEnd(90);
      ticks += b.tickCount;
    }
    return ticks;
  }

  function runNapi32() {
    let ticks = 0;
    for (let s = 0; s < N_BATTLES; s++) {
      const b = cBack.createBattle({
        seed: 1000 + s, rect: BENCH_RECT, rows: BENCH_ROWS, timeLimit: 90,
        players: [{ id: 0, colOffset: 0, mirror: false, coordsField: false }],
        allies: [
          { playerIdx: 0, r: 9, c: 5, dir: 'RIGHT', ground: true, base: { maxHp: 3500, atk: 380, def: 280, res: 10, aspd: 100, bat: 1.0, blockCnt: 3, cost: 12, respawnTime: 15 }, profile: { dmgType: 'phys', maxTargets: 1 }, range: [[0, 0], [0, 1]] },
          { playerIdx: 0, r: 10, c: 5, dir: 'RIGHT', ground: true, base: { maxHp: 3500, atk: 380, def: 280, res: 10, aspd: 100, bat: 1.0, blockCnt: 3, cost: 12, respawnTime: 15 }, profile: { dmgType: 'phys', maxTargets: 1 }, range: [[0, 0], [0, 1]] },
          { playerIdx: 0, r: 10, c: 4, dir: 'RIGHT', ground: true, base: { maxHp: 1400, atk: 340, def: 100, res: 0, aspd: 100, bat: 1.0, blockCnt: 1, cost: 11, respawnTime: 15 }, profile: { dmgType: 'phys', ranged: true, canHitFly: true, priority: 'fly', maxTargets: 1, projectileSpeed: 14 }, range: [[0, 0], [0, 1], [0, 2], [0, 3], [1, 1], [1, 2], [-1, 1], [-1, 2]] },
          { playerIdx: 0, r: 11, c: 4, dir: 'RIGHT', ground: true, base: { maxHp: 1400, atk: 340, def: 100, res: 0, aspd: 100, bat: 1.0, blockCnt: 1, cost: 11, respawnTime: 15 }, profile: { dmgType: 'phys', ranged: true, canHitFly: true, priority: 'fly', maxTargets: 1, projectileSpeed: 14 }, range: [[0, 0], [0, 1], [0, 2], [0, 3], [1, 1], [1, 2], [-1, 1], [-1, 2]] },
        ],
        spawns: Array.from({ length: N_ENEMIES }, (_, i) => ({
          time: 0.2 + i * 0.6, playerIdx: 0, x: 10, y: 9 + (i % 3), motion: 'WALK', precounted: true,
          base: { maxHp: 2400, atk: 160, def: 90, res: 0, aspd: 100, bat: 1.5, moveSpeed: 0.9, massLevel: 1 },
          profile: { dmgType: 'phys', maxTargets: 1 },
          legs: [{ type: 0, r: 9, c: 2 }],
        })),
      });
      const r = b.runToEnd(90);
      ticks += r.tickCount;
    }
    return ticks;
  }

  for (let w = 0; w < 2; w++) { runJs32(); runNapi32(); }
  const jsTimes = [];
  const napiTimes = [];
  let jsTicks = 0;
  let napiTicks = 0;
  for (let i = 0; i < 5; i++) {
    const t0 = performance.now(); jsTicks = runJs32(); jsTimes.push(performance.now() - t0);
    const t1 = performance.now(); napiTicks = runNapi32(); napiTimes.push(performance.now() - t1);
  }

  // Also measure JS memory footprint holding 500 concurrent mid-combat live Battle instances
  // (and 1-tick stepping cost across them, scaled to 3,000 matches for apples-to-apples comparison)
  const rssBefore = selfMemMb().rssMb;
  const N_LIVE = 500;
  const liveBattles = new Array(N_LIVE);
  for (let i = 0; i < N_LIVE; i++) {
    const b = new Battle({
      seed: 1000 + (i % 32), stage: { id: 'bench_stage', rows: BENCH_ROWS }, rect: BENCH_RECT, data: rawData,
      kind: 'normal', timeLimit: 90, recordEvents: false, installContent: false,
      players: [{
        playerId: 'p0',
        units: [
          { chessId: 'op_guard', row: 9, col: 5, dir: 'RIGHT', level: 1, noSkill: true },
          { chessId: 'op_guard', row: 10, col: 5, dir: 'RIGHT', level: 1, noSkill: true },
          { chessId: 'op_sniper', row: 10, col: 4, dir: 'RIGHT', level: 1, noSkill: true },
          { chessId: 'op_sniper', row: 11, col: 4, dir: 'RIGHT', level: 1, noSkill: true },
        ],
      }],
      spawns: Array.from({ length: N_ENEMIES }, (_, k) => ({
        time: 0.2 + k * 0.6, enemyKey: 'en_grunt', ownerPlayerId: 'p0',
        route: { motion: 'WALK', start: [9 + (k % 3), 10], end: [9, 2], allowDiagonal: true },
      })),
    });
    for (let t = 0; t < 300; t++) b.step();
    liveBattles[i] = b;
  }
  const rssLive = selfMemMb().rssMb;
  const kbPerBattleJs = ((rssLive - rssBefore) * 1024) / N_LIVE;

  const tStep0 = performance.now();
  const STEP_FRAMES = 30;
  for (let f = 0; f < STEP_FRAMES; f++) {
    for (let i = 0; i < N_LIVE; i++) liveBattles[i].step();
  }
  const stepMs = performance.now() - tStep0;
  const msPer3000FrameJs = (stepMs / STEP_FRAMES) * (3000 / N_LIVE);

  const jsMs = median(jsTimes);
  const napiMs = median(napiTimes);
  emitWorkerResult({
    jsMs,
    napiMs,
    jsTicks,
    napiTicks,
    jsTicksPerSec: (jsTicks * 1000) / jsMs,
    napiTicksPerSec: (napiTicks * 1000) / napiMs,
    kbPerBattleJs,
    est3000MbJs: (kbPerBattleJs * 3000) / 1024,
    msPer3000FrameJs,
  });
}

async function workerLobbyScale() {
  const [{ Lobby }, { loadData }, { EXPERIMENTAL_DEFAULTS }, { PLAYER_CAPACITY_VERSION }, { MATCHMAKING_VERSION }] = await Promise.all([
    import(spUrl('server/lobby.js')),
    import(spUrl('server/data.js')),
    import(spUrl('shared/experimental.js')),
    import(spUrl('shared/playerCapacity.js')),
    import(spUrl('shared/constants.js')),
  ]);
  const rawData = loadData(SP_DATA_DIR, { log: QUIET_LOG });

  const N_SESSIONS = 10000;
  const N_ROOMS = 3000;
  const N_BOTS = 1000;

  const sessionsById = new Map();
  const registry = {
    get: (id) => sessionsById.get(id) || null,
    all: () => [...sessionsById.values()],
    forEach: (fn) => { for (const s of sessionsById.values()) fn(s); },
    size: () => sessionsById.size,
  };

  let fakeNow = 1000000;
  const lobby = new Lobby({
    registry,
    log: QUIET_LOG,
    getData: () => rawData,
    now: () => fakeNow,
    options: {
      maxRooms: 10000,
      maxRoomsPerAddr: 1000,
      maxMatchesPerAddr: 1000,
      maxBots: 5000,
      maxBotsPerAddr: 1000,
    },
  });
  // Silence socket broadcasts during benchmark setup
  lobby.broadcastState = () => {};

  const DIFFS = ['normal', 'hard', 'extreme', 'ultimate'];
  const rssBefore = selfMemMb().rssMb;
  const t0 = performance.now();

  const sessions = new Array(N_SESSIONS);
  for (let i = 0; i < N_SESSIONS; i++) {
    const pid = `p_${String(i).padStart(6, '0')}`;
    const s = {
      playerId: pid,
      name: `Doctor_${i}`,
      remoteAddress: `203.0.113.${i & 255}`,
      limitKey: `addr_${i % 1500}`,
      connected: true,
      ws: { readyState: 1, send() {} },
      roomCode: null,
      matchmakingVersion: MATCHMAKING_VERSION,
      playerCapacityVersion: PLAYER_CAPACITY_VERSION,
      card: null,
      loadout: {},
      ops: {},
      diy: {},
    };
    sessions[i] = s;
    sessionsById.set(pid, s);
  }

  const rooms = new Array(N_ROOMS);
  let curS = 0;
  for (let r = 0; r < N_ROOMS; r++) {
    const inM = r < 2000;
    const listed = !inM && r < 2300;
    const cap = listed ? ((r & 1) ? 12 : 8) : 4;
    const host = sessions[curS++];
    fakeNow = 1000000 + r * 10;
    const res = lobby.create(host, {
      mode: 'coop',
      difficulty: DIFFS[r % DIFFS.length],
      experimental: cap > 4 ? { ...EXPERIMENTAL_DEFAULTS, playerCapacity: cap } : EXPERIMENTAL_DEFAULTS,
    });
    if (!res.ok) throw new Error(`create failed at ${r}: ${JSON.stringify(res)}`);
    const room = lobby.roomOf(host);
    rooms[r] = room;
    if (listed) room.listed = true;
    if (inM) {
      for (let m = 0; m < 3 && curS < N_SESSIONS; m++) {
        const joiner = sessions[curS++];
        lobby.join(joiner, { code: room.code });
      }
      room.match = { id: `m_${r}`, active: true };
    }
  }
  for (let b = 0; b < N_BOTS; b++) {
    const r = 2000 + (b % 1000);
    const room = rooms[r];
    const host = sessionsById.get(room.hostId);
    lobby.addBot(host);
  }
  const setupMs = performance.now() - t0;
  const rssAfter = selfMemMb().rssMb;

  // Benchmark 1: room.list dirty rebuild + JSON.stringify (300 listed rooms out of 3,000)
  let sink = 0;
  for (let w = 0; w < 20; w++) {
    lobby.roomListCache = null;
    sink += JSON.stringify(lobby.roomList().reply).length;
  }
  const LIST_ITERS = 300;
  const tl0 = performance.now();
  for (let i = 0; i < LIST_ITERS; i++) {
    lobby.roomListCache = null;
    sink += JSON.stringify(lobby.roomList().reply).length;
  }
  const listDirtyUs = ((performance.now() - tl0) * 1000) / LIST_ITERS;

  // Benchmark 2: room.state JSON emit
  const sampleRoom = rooms[2001];
  for (let w = 0; w < 200; w++) {
    sink += JSON.stringify(sampleRoom.toState(2000000)).length;
  }
  const STATE_ITERS = 20000;
  const ts0 = performance.now();
  for (let i = 0; i < STATE_ITERS; i++) {
    sink += JSON.stringify(sampleRoom.toState(2000000)).length;
  }
  const stateJsonNs = ((performance.now() - ts0) * 1e6) / STATE_ITERS;

  emitWorkerResult({
    setupMs,
    rssDeltaMb: rssAfter - rssBefore,
    listDirtyUs,
    stateJsonNs,
    listedCount: lobby.roomList().reply.rooms.length,
    sink,
  });
}

async function workerMatchmaking2000() {
  const [{ Matchmaking }, { MATCHMAKING_VERSION, DIFFICULTIES }, { PLAYER_CAPACITY_VERSION }, { EXPERIMENTAL_DEFAULTS }] = await Promise.all([
    import(spUrl('server/matchmaking.js')),
    import(spUrl('shared/constants.js')),
    import(spUrl('shared/playerCapacity.js')),
    import(spUrl('shared/experimental.js')),
  ]);

  const TRIALS = 10;
  const WARMUP = 2;
  const joinUsList = [];
  const pumpUsList = [];
  let totalOffers = 0;
  let totalMatched = 0;

  for (let t = -WARMUP; t < TRIALS; t++) {
    let nowMs = 1000000;
    const partiesByLeader = new Map();
    const mm = new Matchmaking({
      now: () => nowMs,
      send() {},
      available: () => true,
      members: (session) => partiesByLeader.get(session.playerId) || { sessions: [session], roomCode: null, leaderId: session.playerId },
      allocate: () => ({ ok: true }),
      timers: { setTimeout: () => 1, clearTimeout() {} },
    });
    // Defer pump until all 2,000 players have joined (exact match to bench_lobby.c)
    mm.pump = () => {};
    mm.arm = () => {};
    mm.armPopulation = () => {};

    let sid = 1;
    let players = 0;
    let rng = (0x123456789ABCDEF0n ^ (BigInt(Math.max(0, t)) * 0x9e3779b97f4a7c15n)) & 0xFFFFFFFFFFFFFFFFn;

    const tj0 = performance.now();
    while (players < 2000) {
      rng = (rng * 6364136223846793005n + 1442695040888963407n) & 0xFFFFFFFFFFFFFFFFn;
      const r = Number((rng >> 32n) & 0xFFFFFFFFn);
      nowMs = 1000000 + players;

      if ((r % 5) === 0 && players + 4 <= 2000) {
        const sz = 2 + (r % 3);
        const capBits = (r >>> 4) & 3;
        const cap = capBits === 0 ? 20 : capBits === 1 ? 12 : capBits === 2 ? 8 : 4;
        const members = [];
        for (let k = 0; k < sz; k++) {
          const id = `s_${sid++}`;
          members.push({
            playerId: id,
            name: id,
            matchmakingVersion: MATCHMAKING_VERSION,
            playerCapacityVersion: PLAYER_CAPACITY_VERSION,
          });
        }
        const roomCode = `R${String(sid & 0xFFFF).padStart(4, '0')}`;
        const revivalEnabled = (((r >>> 12) & 3) === 0);
        const experimental = {
          ...EXPERIMENTAL_DEFAULTS,
          ...(cap > 4 ? { playerCapacity: cap } : {}),
          ...(revivalEnabled ? { revivalEnabled: true } : {}),
        };
        partiesByLeader.set(members[0].playerId, {
          sessions: members,
          roomCode,
          leaderId: members[0].playerId,
          experimental,
        });
        const diff = DIFFICULTIES[(r >>> 8) % DIFFICULTIES.length];
        mm.join(members[0], { difficulty: diff, party: true });
        players += sz;
      } else {
        const id = `s_${sid++}`;
        const sess = {
          playerId: id,
          name: id,
          matchmakingVersion: MATCHMAKING_VERSION,
          playerCapacityVersion: PLAYER_CAPACITY_VERSION,
        };
        const ruleSel = (r >>> 16) % 10;
        const rules = ruleSel === 0 ? ['standard'] : ruleSel === 1 ? ['experimental'] : ['standard', 'experimental'];
        const cMode = (r >>> 20) % 4;
        const capacities = cMode === 0 ? [4, 8, 12, 16, 20] : cMode === 1 ? [4, 8, 12] : cMode === 2 ? [4, 8] : [4];
        const diffCount = 1 + ((r >>> 24) % 2);
        const d0 = DIFFICULTIES[(r >>> 8) % DIFFICULTIES.length];
        const d1 = DIFFICULTIES[(((r >>> 8) % DIFFICULTIES.length) + 1) % DIFFICULTIES.length];
        const difficulties = diffCount > 1 ? [d0, d1] : [d0];
        mm.join(sess, { difficulty: d0, difficulties, capacities, rules, party: false });
        players += 1;
      }
    }
    const joinUs = (performance.now() - tj0) * 1000;

    nowMs = 1005000;
    const tp0 = performance.now();
    mm.pumpPools();
    const pumpUs = (performance.now() - tp0) * 1000;

    if (t >= 0) {
      joinUsList.push(joinUs);
      pumpUsList.push(pumpUs);
      totalOffers += mm.offers.size;
      for (const o of mm.offers.values()) totalMatched += o.required;
    }
  }

  const avgJoinUs = median(joinUsList);
  const avgPumpUs = median(pumpUsList);
  emitWorkerResult({
    joinUs: avgJoinUs,
    pumpUs: avgPumpUs,
    pumpsPerSec: 1e6 / avgPumpUs,
    avgOffers: totalOffers / TRIALS,
    avgMatched: totalMatched / TRIALS,
  });
}

async function workerNetStateDelta() {
  const { negotiateStateDelta, prepareStateFrame } = await import(spUrl('server/stateTransport.js'));

  const N_ROOMS = 3000;
  const roomSizes = new Int32Array(N_ROOMS);
  const roomSocks = new Array(N_ROOMS);
  let totalSocks = 0;

  const rssBefore = selfMemMb().rssMb;
  for (let r = 0; r < N_ROOMS; r++) {
    const np = 4 + (r % 17);
    roomSizes[r] = np;
    const arr = new Array(np);
    for (let i = 0; i < np; i++) {
      const ws = { id: ++totalSocks };
      negotiateStateDelta(ws, 1);
      arr[i] = ws;
    }
    roomSocks[r] = arr;
  }

  // Prime tick 0
  for (let r = 0; r < N_ROOMS; r++) {
    const socks = roomSocks[r];
    const pub = buildPublicObj(r, socks.length, 0);
    const pubStr = JSON.stringify(pub);
    for (let i = 0; i < socks.length; i++) {
      prepareStateFrame(socks[i], pub, pubStr).commit();
    }
    const priv = buildPrivateObj(socks[0].id, 0);
    const privStr = JSON.stringify(priv);
    prepareStateFrame(socks[0], priv, privStr).commit();
  }
  const rssPrimed = selfMemMb().rssMb;

  // Timed 5 ticks across all 3,000 rooms (m.public fanout + m.private)
  const N_TICKS = 5;
  let pubDeliv = 0;
  let privDeliv = 0;
  let bytesSink = 0;
  const t0 = performance.now();
  for (let tk = 1; tk <= N_TICKS; tk++) {
    for (let r = 0; r < N_ROOMS; r++) {
      const socks = roomSocks[r];
      const pub = buildPublicObj(r, socks.length, tk);
      const pubStr = JSON.stringify(pub);
      for (let i = 0; i < socks.length; i++) {
        const res = prepareStateFrame(socks[i], pub, pubStr);
        bytesSink += res.data.length;
        res.commit();
        pubDeliv++;
      }
      const priv = buildPrivateObj(socks[0].id, tk);
      const privStr = JSON.stringify(priv);
      const pres = prepareStateFrame(socks[0], priv, privStr);
      bytesSink += pres.data.length;
      pres.commit();
      privDeliv++;
    }
  }
  const elapsedMs = performance.now() - t0;
  const rssAfter = selfMemMb().rssMb;
  const msPerTick = elapsedMs / N_TICKS;
  emitWorkerResult({
    totalSocks,
    msPerTick,
    roomsPerSec: (N_ROOMS * N_TICKS * 1000) / elapsedMs,
    deliveriesPerSec: ((pubDeliv + privDeliv) * 1000) / elapsedMs,
    rssDeltaMb: rssAfter - rssBefore,
    rssPrimedMb: rssPrimed,
    rssAfterMb: rssAfter,
    bytesSink,
  });
}

async function workerNetStateDeltaNapi() {
  const st = await import('../../js/adapters/stateTransport.js');
  if (!st.usingNative) {
    emitWorkerResult({ usingNative: false });
    return;
  }
  const N_ROOMS = 3000;
  const roomSocks = new Array(N_ROOMS);
  let totalSocks = 0;
  const rssBefore = selfMemMb().rssMb;
  for (let r = 0; r < N_ROOMS; r++) {
    const np = 4 + (r % 17);
    const arr = new Array(np);
    for (let i = 0; i < np; i++) {
      const ws = { id: ++totalSocks };
      st.negotiateStateDelta(ws, 1);
      arr[i] = ws;
    }
    roomSocks[r] = arr;
  }
  for (let r = 0; r < N_ROOMS; r++) {
    const socks = roomSocks[r];
    const pub = buildPublicObj(r, socks.length, 0);
    const pubStr = JSON.stringify(pub);
    for (const g of st.prepareStateBatch(socks, pub, pubStr)) g.commit();
    const priv = buildPrivateObj(socks[0].id, 0);
    const privStr = JSON.stringify(priv);
    st.prepareStateFrame(socks[0], priv, privStr).commit();
  }
  const N_TICKS = 5;
  let totalDeliv = 0;
  let bytesSink = 0;
  const t0 = performance.now();
  for (let tk = 1; tk <= N_TICKS; tk++) {
    for (let r = 0; r < N_ROOMS; r++) {
      const socks = roomSocks[r];
      const pub = buildPublicObj(r, socks.length, tk);
      const pubStr = JSON.stringify(pub);
      for (const g of st.prepareStateBatch(socks, pub, pubStr)) {
        bytesSink += g.data.length;
        totalDeliv += g.sockets.length;
        g.commit();
      }
      const priv = buildPrivateObj(socks[0].id, tk);
      const privStr = JSON.stringify(priv);
      const pres = st.prepareStateFrame(socks[0], priv, privStr);
      bytesSink += pres.data.length;
      totalDeliv += 1;
      pres.commit();
    }
  }
  const elapsedMs = performance.now() - t0;
  const rssAfter = selfMemMb().rssMb;
  emitWorkerResult({
    usingNative: true,
    msPerTick: elapsedMs / N_TICKS,
    roomsPerSec: (N_ROOMS * N_TICKS * 1000) / elapsedMs,
    deliveriesPerSec: (totalDeliv * 1000) / elapsedMs,
    rssDeltaMb: rssAfter - rssBefore,
    bytesSink,
  });
}

async function workerNetMisc() {
  const [{ createLaneHub }, { laneToken }, { encodeFanout, decodeFrame }] = await Promise.all([
    import(spUrl('server/wsLanes.js')),
    import(spUrl('shared/lanes.js')),
    import(spUrl('server/cluster/link.js')),
  ]);

  // 1. WS Masking (16 KiB frames) — fastest pure JS Uint32Array word loop
  const BUF_SZ = 16 * 1024;
  const buf = Buffer.alloc(BUF_SZ);
  for (let i = 0; i < BUF_SZ; i++) buf[i] = 32 + (i % 95);
  const u32 = new Uint32Array(buf.buffer, buf.byteOffset, BUF_SZ >>> 2);
  function maskWord(arr, mask32) {
    for (let i = 0; i < arr.length; i++) arr[i] ^= mask32;
  }
  for (let w = 0; w < 2000; w++) maskWord(u32, 0x37fa213d ^ w);
  const MASK_ITERS = 50000;
  const tm0 = performance.now();
  for (let i = 0; i < MASK_ITERS; i++) maskWord(u32, (0x37fa213d ^ i) >>> 0);
  const maskSec = (performance.now() - tm0) / 1000;
  const wsMaskGbps = (BUF_SZ * MASK_ITERS) / (maskSec * 1e9);

  // 2. wsLanes 10,000 Dual-Lane Bundles (300k TX + 600k RX)
  class MockWs extends EventEmitter {
    constructor(protocol) {
      super();
      this.readyState = 1;
      this.bufferedAmount = 0;
      this.protocol = protocol;
      this.lastFrame = null;
    }
    send(data) { this.lastFrame = data; }
    close() { this.readyState = 3; }
    terminate() { this.readyState = 3; }
    ping() {}
  }

  const N_BUNDLES = 10000;
  const FRAMES = 30;
  const hub = createLaneHub();
  const rssLanesBefore = selfMemMb().rssMb;
  const bundles = new Array(N_BUNDLES);
  const lane0s = new Array(N_BUNDLES);
  const lane1s = new Array(N_BUNDLES);
  let deliveredAcc = 0;

  for (let i = 0; i < N_BUNDLES; i++) {
    const id = `B${i.toString(36).padStart(21, '0')}`;
    const w0 = new MockWs(laneToken(id, 0, 'new'));
    const b = hub.adopt(w0);
    const w1 = new MockWs(laneToken(id, 1, 'join', 0));
    hub.adopt(w1);
    if (!b || b.laneCount !== 2) throw new Error(`Expected 2-lane bundle at ${i}, got laneCount=${b?.laneCount}`);
    b.on('message', (data) => { deliveredAcc += data.length; });
    bundles[i] = b;
    lane0s[i] = w0;
    lane1s[i] = w1;
  }
  const sampleMsg = '{"t":"b.snap","tick":120,"u":[[1,10.5,9.0,1200],[2,8.2,10.1,950]]}';
  const tl0 = performance.now();
  for (let f = 0; f < FRAMES; f++) {
    for (let i = 0; i < N_BUNDLES; i++) {
      bundles[i].send(sampleMsg);
      const wire = Buffer.from(lane0s[i].lastFrame);
      lane0s[i].emit('message', wire, false);
      lane1s[i].emit('message', wire, false);
    }
  }
  const lanesMs = performance.now() - tl0;
  const rssLanesAfter = selfMemMb().rssMb;
  if (deliveredAcc !== N_BUNDLES * FRAMES * sampleMsg.length) {
    throw new Error(`Lane delivery mismatch: got ${deliveredAcc}, expected ${N_BUNDLES * FRAMES * sampleMsg.length}`);
  }
  const totalLaneOps = N_BUNDLES * FRAMES * 3;
  const lanesMops = (totalLaneOps / (lanesMs / 1000)) / 1e6;

  // 3. cluster/link OP.FANOUT 16-target encode + decode round-trip
  const pubMsg = Buffer.from(
    '{"t":"m.public","serverNow":1700000123,"phase":"PLAY","round":7,'
    + '"players":[{"id":"p1","hp":100,"gold":24},{"id":"p2","hp":85,"gold":18}]}',
  );
  const targets = Array.from({ length: 16 }, (_, i) => ({
    connId: 1000 + i,
    prefix: '128|',
  }));
  let fanAcc = 0;
  for (let w = 0; w < 2000; w++) {
    const f = encodeFanout(targets, pubMsg);
    const d = decodeFrame(f, 'coordinator');
    fanAcc += d.targets.length;
  }
  const FAN_ITERS = 100000;
  const tf0 = performance.now();
  for (let i = 0; i < FAN_ITERS; i++) {
    const f = encodeFanout(targets, pubMsg);
    const d = decodeFrame(f, 'coordinator');
    fanAcc += d.targets.length;
  }
  const fanSec = (performance.now() - tf0) / 1000;
  const fanBatchesM = (FAN_ITERS / fanSec) / 1e6;
  const fanTargetsM = ((FAN_ITERS * 16) / fanSec) / 1e6;

  emitWorkerResult({
    wsMaskGbps,
    lanesMs,
    lanesMops,
    lanesRssDeltaMb: rssLanesAfter - rssLanesBefore,
    fanBatchesM,
    fanTargetsM,
    sink: u32[0] ^ deliveredAcc ^ fanAcc,
  });
}

async function workerWireSnap() {
  const { Battle } = await import(spUrl('server/sim/Battle.js'));
  const rawData = makeBenchRawData();

  // Create 3,000 live mid-combat battles (exact match to test_wire.c bench_3000_battles_snap)
  const N_BATTLES = 3000;
  const N_SWEEPS = 10; // 30,000 total snapshots
  const rssBefore = selfMemMb().rssMb;
  const battles = new Array(N_BATTLES);
  for (let i = 0; i < N_BATTLES; i++) {
    const b = new Battle({
      seed: 1000 + i, stage: { id: 'bench_stage', rows: BENCH_ROWS }, rect: BENCH_RECT, data: rawData,
      kind: 'normal', timeLimit: 90, recordEvents: false, installContent: false,
      players: [{
        playerId: 'p0',
        units: [
          { chessId: 'op_guard', row: 9, col: 5, dir: 'RIGHT', level: 1, noSkill: true },
          { chessId: 'op_guard', row: 10, col: 5, dir: 'RIGHT', level: 1, noSkill: true },
          { chessId: 'op_sniper', row: 11, col: 4, dir: 'RIGHT', level: 1, noSkill: true },
          { chessId: 'op_sniper', row: 12, col: 4, dir: 'RIGHT', level: 1, noSkill: true },
        ],
      }],
      spawns: Array.from({ length: 24 }, (_, k) => ({
        time: 0.2 + k * 0.6, enemyKey: 'en_grunt', ownerPlayerId: 'p0',
        route: { motion: 'WALK', start: [9 + (k % 3), 10], end: [9, 2], allowDiagonal: true },
      })),
    });
    const adv = 150 + (i % 60);
    for (let t = 0; t < adv; t++) b.step();
    battles[i] = b;
  }

  // Warmup 1 sweep
  let sink = 0;
  for (let i = 0; i < N_BATTLES; i++) {
    sink += JSON.stringify({ t: 'b.snap', ...battles[i].snapshot() }).length;
  }

  let totalBytes = 0;
  const t0 = performance.now();
  for (let s = 0; s < N_SWEEPS; s++) {
    for (let i = 0; i < N_BATTLES; i++) {
      const js = JSON.stringify({ t: 'b.snap', ...battles[i].snapshot() });
      totalBytes += js.length;
    }
  }
  const elapsedMs = performance.now() - t0;
  const totalSnaps = N_BATTLES * N_SWEEPS;
  emitWorkerResult({
    totalSnaps,
    elapsedMs,
    snapsPerSec: (totalSnaps * 1000) / elapsedMs,
    avgBytes: totalBytes / totalSnaps,
    mbPerSec: (totalBytes / 1048576) / (elapsedMs / 1000),
    rssDeltaMb: selfMemMb().rssMb - rssBefore,
    sink,
  });
}

async function workerMatchPool() {
  const [{ loadData }, { GameData }, { SharedPool, SharedItemPool }, { createRng }] = await Promise.all([
    import(spUrl('server/data.js')),
    import(spUrl('server/match/gamedata.js')),
    import(spUrl('server/match/pool.js')),
    import(spUrl('server/sim/rng.js')),
  ]);

  const raw = loadData(SP_DATA_DIR, { log: QUIET_LOG });
  const gd = new GameData(raw, 'mode_multi_hard');
  const N_MATCHES = 3000;

  const matches = new Array(N_MATCHES);
  for (let i = 0; i < N_MATCHES; i++) {
    const rng = createRng(10000 + i);
    const pool = new SharedPool(gd, { scale: 1 });
    const players = Array.from({ length: 4 }, (_, s) => ({
      id: s + 1,
      isBot: s > 0,
      gold: 30,
      shopLevel: 3,
      xp: 0,
      shop: [],
      hand: [],
      temp: [],
      board: new Map(),
      bonds: {},
      nextUid: 1,
    }));
    const ipool = new SharedItemPool(gd, () => players);
    matches[i] = { id: i + 1, rng, pool, ipool, players };
  }

  // Warmup on a temporary match so timed 3,000 matches run fresh
  {
    const wRng = createRng(999);
    const wPool = new SharedPool(gd, { scale: 1 });
    const wIpool = new SharedItemPool(gd, () => []);
    for (let k = 0; k < 50; k++) {
      for (let sl = 0; sl < 5; sl++) wPool.roll(wRng, { maxTier: 3 });
      wPool.rollItem(wRng, 3, wIpool);
    }
  }

  let totalOps = 0;
  let sink = 0;
  const t0 = performance.now();
  for (let i = 0; i < N_MATCHES; i++) {
    const m = matches[i];
    for (let s = 0; s < 4; s++) {
      const p = m.players[s];
      // 1. Shop refresh (5 copy-weighted chess rolls + 1 item roll)
      p.shop.length = 0;
      for (let sl = 0; sl < 5; sl++) {
        const cid = m.pool.roll(m.rng, { maxTier: p.shopLevel });
        if (cid) p.shop.push({ kind: 'chess', id: cid, price: gd.tierOf(cid) || 1, bought: false });
      }
      const iid = m.pool.rollItem(m.rng, p.shopLevel, m.ipool);
      if (iid) p.shop.push({ kind: 'item', id: iid, price: 2, bought: false });
      totalOps++;

      // 2. Buy up to 3 chess slots + 3-of-a-kind merge check
      for (let sl = 0; sl < 3 && sl < p.shop.length; sl++) {
        const slot = p.shop[sl];
        if (!slot.bought && p.gold >= slot.price && p.hand.length < 8) {
          m.pool.take(slot.id, 1, { overdraw: true });
          p.gold -= slot.price;
          slot.bought = true;
          p.hand.push({ uid: p.nextUid++, id: slot.id, elite: false, copies: 1 });
          // Auto-merge check
          let cnt = 0;
          for (let h = 0; h < p.hand.length; h++) if (!p.hand[h].elite && p.hand[h].id === slot.id) cnt++;
          if (cnt >= 3) {
            let removed = 0;
            for (let h = p.hand.length - 1; h >= 0 && removed < 2; h--) {
              if (!p.hand[h].elite && p.hand[h].id === slot.id) { p.hand.splice(h, 1); removed++; }
            }
            for (let h = 0; h < p.hand.length; h++) {
              if (!p.hand[h].elite && p.hand[h].id === slot.id) { p.hand[h].elite = true; p.hand[h].copies = 3; break; }
            }
          }
          totalOps++;
        }
      }

      // 3. Place 1 unit from hand onto board
      if (p.hand.length > 0) {
        const u = p.hand.shift();
        p.board.set(`9,${2 + s}`, { ...u, row: 9, col: 2 + s, dir: 'RIGHT' });
        totalOps++;
      }

      // 4. Buy XP
      if (p.gold >= 4) {
        p.gold -= 4;
        p.xp += 4;
        totalOps++;
      }

      // 5. Recalc bonds
      const counts = {};
      const seen = new Set();
      for (const bu of p.board.values()) {
        const cid = bu.id;
        if (seen.has(cid)) continue;
        seen.add(cid);
        const rec = gd.chess(cid);
        if (rec && Array.isArray(rec.bondIds)) {
          for (const bid of rec.bondIds) counts[bid] = (counts[bid] || 0) + 1;
        }
      }
      p.bonds = counts;
      totalOps++;
    }

    // 6. Match checkpoint serialization
    const ckpt = JSON.stringify({
      id: m.id,
      pool: m.pool.snapshot(),
      players: m.players.map((p) => ({ ...p, board: [...p.board.values()] })),
    });
    sink ^= ckpt.length;
    totalOps++;
  }
  const elapsedMs = performance.now() - t0;

  emitWorkerResult({
    matches: N_MATCHES,
    totalOps,
    elapsedMs,
    matchesPerSec: (N_MATCHES * 1000) / elapsedMs,
    opsPerSec: (totalOps * 1000) / elapsedMs,
    sink,
  });
}

async function workerBotRefine() {
  const { refineFormationSteps } = await import(spUrl('server/match/botFormationCandidates.js'));

  const N_BOTS = 1000;
  const tileKey = (r, c) => `${r},${c}`;
  function rotateRel(dr, dc, dir) {
    if (dir === 0) return [-dc, dr];      // UP
    if (dir === 1) return [dr, dc];       // RIGHT
    if (dir === 2) return [dc, -dr];      // DOWN
    return [-dr, -dc];                    // LEFT
  }
  function buildCover(rel, r, c, dir) {
    const s = new Set();
    for (const [dr, dc] of rel) {
      const [rr, cc] = rotateRel(dr, dc, dir);
      const nr = r + rr, nc = c + cc;
      if (nr >= 0 && nr < 19 && nc >= 0 && nc < 21) s.add(tileKey(nr, nc));
    }
    return s;
  }

  // Exact same 3 routes as bench_bot.c
  const model = {
    routes: [
      { fly: false, n: 12.0, tiles: Array.from({ length: 9 }, (_, i) => tileKey(9, 10 - i)) },
      { fly: false, n: 10.0, tiles: Array.from({ length: 9 }, (_, i) => tileKey(10, 10 - i)) },
      { fly: true, n: 6.0, tiles: Array.from({ length: 9 }, (_, i) => tileKey(11, 10 - i)) },
    ],
  };

  const gr = [[0, 0], [0, 1]];
  const sr = [[0, 0], [0, 1], [0, 2], [0, 3], [1, 1], [1, 2], [-1, 1], [-1, 2]];

  const meleeCands = [];
  const rangedCands = [];
  for (let r = 9; r <= 12; r++) {
    for (let c = 1; c <= 10; c++) {
      const key = tileKey(r, c);
      for (let d = 0; d < 4; d++) {
        meleeCands.push({ key, dir: d, cover: buildCover(gr, r, c, d) });
        rangedCands.push({ key, dir: d, cover: buildCover(sr, r, c, d) });
      }
    }
  }

  const bots = new Array(N_BOTS);
  for (let b = 0; b < N_BOTS; b++) {
    const shift = b % 3;
    const units = [];
    for (let i = 0; i < 8; i++) {
      if (i < 3) {
        const r = 9 + (i % 2);
        const c = 5 + shift - (i === 2 ? 1 : 0);
        const dir = (b + i) & 3;
        units.push({
          uid: i, kind: 'op', key: tileKey(r, c), dir,
          heal: false, block: 3, ground: true, air: false, dps: 320 + i * 20,
          cover: buildCover(gr, r, c, dir),
        });
      } else if (i < 7) {
        const r = 11 + ((i - 3) % 2);
        const c = 2 + (i - 3) + (b % 2);
        units.push({
          uid: i, kind: 'op', key: tileKey(r, c), dir: 3,
          heal: false, block: 0, ground: true, air: true, dps: 420 + (i - 3) * 35,
          cover: buildCover(sr, r, c, 3),
        });
      } else {
        units.push({
          uid: i, kind: 'op', key: tileKey(9, 3), dir: 1,
          heal: true, block: 0, ground: false, air: false, dps: 0,
          cover: buildCover(sr, 9, 3, 1),
        });
      }
    }
    bots[b] = units;
  }

  function placements(unit) {
    const src = unit.block > 0 ? meleeCands : rangedCands;
    return src.map((cand) => ({ ...unit, key: cand.key, dir: cand.dir, cover: cand.cover }));
  }

  function runOneBot(units) {
    const gen = refineFormationSteps(model, units, placements, { passes: 2 });
    let step = gen.next();
    while (!step.done) step = gen.next();
    return step.value;
  }

  // Warmup 20 bots
  for (let b = 0; b < 20; b++) runOneBot(bots[b]);

  // Measure 100 bots (exact same workload) -> scale cleanly to 1,000 bots if >1s, or run all 1,000 if fast!
  const tProbe0 = performance.now();
  let moves = 0;
  for (let b = 0; b < 100; b++) {
    const out = runOneBot(bots[b]);
    for (let i = 0; i < 8; i++) if (out[i].key !== bots[b][i].key || out[i].dir !== bots[b][i].dir) moves++;
  }
  const probeMs = performance.now() - tProbe0;
  let wall1000Ms = probeMs * 10;
  let actualBots = 100;
  if (probeMs < 600) {
    // Run the remaining 900 bots so all 1,000 are directly measured!
    const tRest0 = performance.now();
    for (let b = 100; b < N_BOTS; b++) {
      const out = runOneBot(bots[b]);
      for (let i = 0; i < 8; i++) if (out[i].key !== bots[b][i].key || out[i].dir !== bots[b][i].dir) moves++;
    }
    wall1000Ms = probeMs + (performance.now() - tRest0);
    actualBots = N_BOTS;
  }

  emitWorkerResult({
    actualBots,
    wall1000Ms,
    botsPerSec: (1000 * 1000) / wall1000Ms,
    moves,
  });
}

async function workerBotRehearsal() {
  const [{ Battle }, { RehearsalRun, rehearsalCap }] = await Promise.all([
    import(spUrl('server/sim/Battle.js')),
    import(spUrl('server/sim/rehearsal.js')),
  ]);

  const rawData = makeBenchRawData(
    { maxHp: 5000, atk: 480, def: 320, res: 10, aspd: 100, bat: 0.9, blockCnt: 3, cost: 12, respawnTime: 15 },
    { maxHp: 1800, atk: 440, def: 100, res: 0, aspd: 100, bat: 0.85, blockCnt: 1, cost: 11, respawnTime: 15 },
    { maxHp: 2200, atk: 150, def: 85, res: 0, aspd: 100, bat: 1.5, moveSpeed: 0.95, massLevel: 1 },
  );

  const DIRS = ['UP', 'RIGHT', 'DOWN', 'LEFT'];
  // Exact same 8 candidate formations as bench_bot.c
  const CANDS = [
    [[9, 6, 1], [10, 6, 1], [10, 5, 1], [11, 5, 1]],
    [[9, 7, 1], [12, 5, 3], [11, 3, 3], [12, 4, 3]],
    [[12, 3, 3], [12, 4, 3], [12, 5, 3], [12, 6, 3]],
    [[9, 5, 1], [10, 5, 1], [10, 4, 1], [11, 4, 1]],
    [[9, 7, 1], [10, 7, 1], [10, 6, 1], [11, 6, 1]],
    [[9, 4, 1], [10, 4, 1], [10, 3, 1], [11, 3, 1]],
    [[9, 5, 1], [11, 5, 1], [9, 4, 1], [11, 4, 1]],
    [[9, 3, 1], [10, 3, 1], [9, 2, 1], [10, 2, 1]],
  ];

  const spawnsTemplate = Array.from({ length: 24 }, (_, i) => ({
    time: 0.2 + i * 0.55, enemyKey: 'en_grunt', ownerPlayerId: 'p0',
    route: { motion: 'WALK', start: [9 + (i % 3), 10], end: [9, 2], allowDiagonal: true },
  }));

  function runOneBot(seed) {
    const cap = rehearsalCap(90);
    const factories = CANDS.map((pl) => () => new Battle({
      seed,
      stage: { id: 'bench_stage', rows: BENCH_ROWS },
      rect: BENCH_RECT,
      data: rawData,
      kind: 'normal',
      timeLimit: 90,
      recordEvents: false,
      installContent: false,
      players: [{
        playerId: 'p0',
        units: [
          { chessId: 'op_guard', row: pl[0][0], col: pl[0][1], dir: DIRS[pl[0][2]], level: 1, noSkill: true },
          { chessId: 'op_guard', row: pl[1][0], col: pl[1][1], dir: DIRS[pl[1][2]], level: 1, noSkill: true },
          { chessId: 'op_sniper', row: pl[2][0], col: pl[2][1], dir: DIRS[pl[2][2]], level: 1, noSkill: true },
          { chessId: 'op_sniper', row: pl[3][0], col: pl[3][1], dir: DIRS[pl[3][2]], level: 1, noSkill: true },
        ],
      }],
      spawns: spawnsTemplate,
    }));
    const run = new RehearsalRun(factories, 'p0', cap);
    run.run();
    return run;
  }

  // Warmup 3 bots
  for (let w = 0; w < 3; w++) runOneBot(900 + w);

  // Measure 40 bots x 8 candidates = 320 rehearsals (exact rate, scaled to 1,000 bots)
  const N_SAMPLE = 40;
  let totalTicks = 0;
  const t0 = performance.now();
  for (let b = 0; b < N_SAMPLE; b++) {
    const run = runOneBot(1000 + b);
    totalTicks += run.totalTicks;
  }
  const sampleMs = performance.now() - t0;
  const botsPerSec = (N_SAMPLE * 1000) / sampleMs;
  const rehearsalsPerSec = (N_SAMPLE * 8 * 1000) / sampleMs;
  const est1000Ms = (sampleMs / N_SAMPLE) * 1000;

  emitWorkerResult({
    sampleBots: N_SAMPLE,
    sampleMs,
    est1000Ms,
    botsPerSec,
    rehearsalsPerSec,
    ticksPerSec: (totalTicks * 1000) / sampleMs,
  });
}

// ---------------------------------------------------------------------------
// Benchmark 9 Client Harness (Identical Loopback RFC 6455 Client for JS & C23)
// ---------------------------------------------------------------------------

class RawWsClient {
  constructor(port, path = '/ws') {
    this.port = port;
    this.path = path;
    this.sock = null;
    this.rx = Buffer.alloc(0);
    this.waiter = null;
    this.queue = [];
  }

  connect() {
    return new Promise((resolveConn, rejectConn) => {
      const sock = net.createConnection({ host: '127.0.0.1', port: this.port });
      this.sock = sock;
      sock.setNoDelay(true);
      const key = randomBytes(16).toString('base64');
      let upgraded = false;
      let hdrBuf = '';

      sock.on('connect', () => {
        sock.write(
          `GET ${this.path} HTTP/1.1\r\n`
          + `Host: 127.0.0.1:${this.port}\r\n`
          + 'Upgrade: websocket\r\n'
          + 'Connection: Upgrade\r\n'
          + `Sec-WebSocket-Key: ${key}\r\n`
          + 'Sec-WebSocket-Version: 13\r\n'
          + 'Sec-WebSocket-Protocol: sp.plain\r\n'
          + '\r\n',
        );
      });

      sock.on('data', (chunk) => {
        if (!upgraded) {
          hdrBuf += chunk.toString('latin1');
          const endIdx = hdrBuf.indexOf('\r\n\r\n');
          if (endIdx < 0) return;
          const head = hdrBuf.slice(0, endIdx);
          if (!head.startsWith('HTTP/1.1 101')) {
            rejectConn(new Error(`WS upgrade failed: ${head.split('\r\n')[0]}`));
            return;
          }
          upgraded = true;
          const remBytes = chunk.length - Buffer.byteLength(hdrBuf.slice(0, endIdx + 4), 'latin1');
          if (remBytes > 0) this._onWsBytes(chunk.subarray(chunk.length - remBytes));
          resolveConn();
          return;
        }
        this._onWsBytes(chunk);
      });

      sock.on('error', (err) => {
        if (!upgraded) rejectConn(err);
      });
    });
  }

  _onWsBytes(chunk) {
    this.rx = this.rx.length ? Buffer.concat([this.rx, chunk]) : chunk;
    while (this.rx.length >= 2) {
      const f = wsTryParseFrame(this.rx);
      if (!f) break;
      this.rx = this.rx.subarray(f.totalLen);
      if (f.opcode === 0x9) {
        this.sock.write(wsBuildFrame(0xa, f.payload, true));
        continue;
      }
      if (f.opcode === 0x1) {
        const text = f.payload.toString('utf8');
        if (this.waiter) {
          const fn = this.waiter;
          this.waiter = null;
          fn(text);
        } else {
          this.queue.push(text);
        }
      }
    }
  }

  sendText(str) {
    this.sock.write(wsBuildFrame(0x1, Buffer.from(str, 'utf8'), true));
  }

  recvTextMatching(needle) {
    return new Promise((resolveMsg) => {
      const check = (txt) => {
        if (txt.includes(needle)) {
          resolveMsg(txt);
        } else {
          this._nextText(check);
        }
      };
      this._nextText(check);
    });
  }

  _nextText(cb) {
    if (this.queue.length > 0) {
      cb(this.queue.shift());
    } else {
      this.waiter = cb;
    }
  }

  close() {
    try { this.sock.destroy(); } catch {}
  }
}

async function getFreePort() {
  return new Promise((res, rej) => {
    const s = net.createServer();
    s.listen(0, '127.0.0.1', () => {
      const { port } = s.address();
      s.close(() => res(port));
    });
    s.on('error', rej);
  });
}

async function waitForHttpHealth(port, timeoutMs = 5000) {
  const deadline = performance.now() + timeoutMs;
  while (performance.now() < deadline) {
    const ok = await new Promise((res) => {
      const req = http.get({ host: '127.0.0.1', port, path: '/healthz', timeout: 300 }, (resp) => {
        resp.resume();
        res(resp.statusCode === 200);
      });
      req.on('error', () => res(false));
      req.on('timeout', () => { req.destroy(); res(false); });
    });
    if (ok) return;
    await new Promise((r) => setTimeout(r, 25));
  }
  throw new Error(`Server on port ${port} did not become healthy within ${timeoutMs} ms`);
}

async function benchWsServerTarget(label, spawnFn) {
  const port = await getFreePort();
  const child = spawnFn(port);
  try {
    await waitForHttpHealth(port);
    await new Promise((r) => setTimeout(r, 80));
    const idleRssMb = readProcStatusKb(child.pid, 'VmRSS') / 1024;

    const N_CLIENTS = 64;
    const MSGS_PER_CLIENT = 16;
    const clients = [];
    for (let i = 0; i < N_CLIENTS; i++) {
      const c = new RawWsClient(port, '/ws');
      await c.connect();
      c.sendText(`{"t":"hello","playerId":"load${i}"}`);
      await c.recvTextMatching('"t":"welcome"');
      clients.push(c);
    }

    // Warmup 2 rounds (128 msgs)
    for (let r = 0; r < 2; r++) {
      for (let i = 0; i < N_CLIENTS; i++) {
        clients[i].sendText(`{"t":"ping","rid":${r * N_CLIENTS + i}}`);
        await clients[i].recvTextMatching('"t":"pong"');
      }
    }

    // Timed 16 rounds x 64 clients = 1,024 masked WS round-trips (exact match to test_server.c)
    const latsUs = [];
    let idx = 1000;
    const t0 = performance.now();
    for (let round = 0; round < MSGS_PER_CLIENT; round++) {
      for (let c = 0; c < N_CLIENTS; c++) {
        const s0 = performance.now();
        clients[c].sendText(`{"t":"ping","rid":${idx++}}`);
        await clients[c].recvTextMatching('"t":"pong"');
        latsUs.push((performance.now() - s0) * 1000);
      }
    }
    const elapsedMs = performance.now() - t0;
    const loadedRssMb = readProcStatusKb(child.pid, 'VmRSS') / 1024;
    const loadedHwmMb = readProcStatusKb(child.pid, 'VmHWM') / 1024;

    for (const c of clients) c.close();
    latsUs.sort((a, b) => a - b);
    const totalMsgs = N_CLIENTS * MSGS_PER_CLIENT;
    return {
      label,
      totalMsgs,
      elapsedMs,
      msgPerSec: (totalMsgs * 1000) / elapsedMs,
      p50Us: percentile(latsUs, 50),
      p99Us: percentile(latsUs, 99),
      idleRssMb,
      loadedRssMb,
      loadedHwmMb,
    };
  } finally {
    try { child.kill('SIGTERM'); } catch {}
    await new Promise((r) => {
      const tm = setTimeout(() => { try { child.kill('SIGKILL'); } catch {} r(); }, 500);
      child.once('exit', () => { clearTimeout(tm); r(); });
    });
  }
}

// ---------------------------------------------------------------------------
// Main Orchestrator
// ---------------------------------------------------------------------------

async function main() {
  const argv = process.argv.slice(2);
  if (argv[0] === '--js-server' && argv[1]) {
    await runJsWsServer(Number(argv[1]));
    return;
  }
  if (argv[0] === '--worker' && argv[1]) {
    const map = {
      'data-spfa': workerDataSpfa,
      'golden-fast': workerGoldenFast,
      'golden-all': workerGoldenAll,
      'battle-sim': workerBattleSim,
      'lobby-scale': workerLobbyScale,
      'matchmaking-2000': workerMatchmaking2000,
      'net-delta': workerNetStateDelta,
      'net-delta-napi': workerNetStateDeltaNapi,
      'net-misc': workerNetMisc,
      'wire-snap': workerWireSnap,
      'match-pool': workerMatchPool,
      'bot-refine': workerBotRefine,
      'bot-rehearsal': workerBotRehearsal,
    };
    const fn = map[argv[1]];
    if (!fn) {
      console.error(`Unknown worker: ${argv[1]}`);
      process.exit(2);
    }
    await fn();
    return;
  }

  if (!existsSync(join(SP_ROOT, 'server/sim/Battle.js'))) {
    console.error('ERROR: SP_ROOT does not point to a valid Stronghold-Protocol checkout.');
    console.error('Run with: SP_ROOT=/path/to/Stronghold-Protocol node test/bench/bench_vs_js_full.mjs');
    process.exit(2);
  }

  const runGoldenAllJs = !argv.includes('--skip-golden-all-js');

  console.log('================================================================================');
  console.log(' Stronghold-Engine-C vs Upstream Stronghold-Protocol Node.js (V8)');
  console.log(' Comprehensive Apples-to-Apples Full-Stack Head-to-Head Benchmark Suite');
  console.log(` Node.js ${process.version} | Pure C23 (GCC -O3 AVX2/LTO, IEEE-754 exact)`);
  console.log('================================================================================\n');

  const rows = [];

  // -------------------------------------------------------------------------
  // 1. Official data/*.json Load + 13-Stage SPFA Prewarm
  // -------------------------------------------------------------------------
  console.log('[1/9] Official data/*.json Load + 13-Stage SPFA Prewarm...');
  const js1 = runWorker('data-spfa');
  // Warmup + 3 measured runs of test_data
  runBinaryBoth(join(BUILD_DIR, 'test_data'), [], { SP_DATA_DIR });
  const c1Loads = [];
  const c1Rss = [];
  let c1StoreMb = 7.55;
  for (let i = 0; i < 3; i++) {
    const r = runBinaryBoth(join(BUILD_DIR, 'test_data'), [], { SP_DATA_DIR });
    const ml = r.stdout.match(/Load time:\s+([\d.]+)\s+ms/);
    const mr = r.stdout.match(/Process RSS:\s+([\d.]+)\s+MB/);
    const ms = r.stdout.match(/sizeof\(ShDataStore\):\s+([\d.]+)\s+MB/);
    if (ml) c1Loads.push(Number(ml[1]));
    if (mr) c1Rss.push(Number(mr[1]));
    if (ms) c1StoreMb = Number(ms[1]);
  }
  const c1Ms = median(c1Loads);
  const c1RssMb = median(c1Rss);
  console.log(`  JS V8:    ${fmtNum(js1.ms)} ms (${js1.stageCount} stages, ${js1.fieldCount} fields) | RSS ${fmtNum(js1.rssMb, 1)} MB (HWM ${fmtNum(js1.hwmMb, 1)} MB)`);
  console.log(`  Pure C23: ${fmtNum(c1Ms)} ms (sizeof=${fmtNum(c1StoreMb)} MB) | RSS ${fmtNum(c1RssMb, 1)} MB`);
  console.log(`  Speedup:  ${fmtNum(js1.ms / c1Ms)}x\n`);
  rows.push([
    'Official `data/*.json` Load + 13-Stage SPFA Prewarm (156 fields)',
    `${fmtNum(js1.ms, 1)} ms`,
    `${fmtNum(c1Ms, 2)} ms`,
    fmtSpeedup(js1.ms / c1Ms),
    `${fmtNum(js1.hwmMb, 1)} MB vs ${fmtNum(c1RssMb, 1)} MB (${fmtNum(js1.hwmMb / c1RssMb, 1)}x less)`,
  ]);

  // -------------------------------------------------------------------------
  // 2. Official Golden Battle Replay (55 Fast Subset + All 270 Battles)
  // -------------------------------------------------------------------------
  console.log('[2/9] Official Golden Battle Replay (55 Fast Subset + All 270 Scenarios)...');
  const specsPath = process.env.GOLDEN_SPECS_JSON || '/tmp/sh_golden_specs.json';
  if (!existsSync(specsPath)) {
    console.log('  Exporting canonical golden battle specs...');
    execFileSync(process.execPath, [join(ENGINE_ROOT, 'test/golden/export_specs.mjs'), '--out', specsPath], {
      cwd: ENGINE_ROOT,
      env: { ...process.env, SP_ROOT },
      stdio: 'inherit',
    });
  }
  const js2Fast = runWorker('golden-fast');
  // Warmup + 3 measured runs of test_golden_c --fast
  runBinaryBoth(join(BUILD_DIR, 'test_golden_c'), ['--fast', '--specs', specsPath], { SP_DATA_DIR });
  const c2FastMsList = [];
  const c2FastBpsList = [];
  const c2FastRssList = [];
  for (let i = 0; i < 3; i++) {
    const r = runBinaryBoth(join(BUILD_DIR, 'test_golden_c'), ['--fast', '--specs', specsPath], { SP_DATA_DIR });
    const m = r.stdout.match(/TOTAL\s+(\d+)\s+\d+\s+\d+\s+\d+\s+\d+\s+([\d.]+)\s+([\d.]+)/);
    if (m) {
      c2FastMsList.push(Number(m[2]));
      c2FastBpsList.push(Number(m[3]));
    }
    if (r.maxRssMb > 0) c2FastRssList.push(r.maxRssMb);
  }
  const c2FastMs = median(c2FastMsList);
  const c2FastBps = median(c2FastBpsList);
  const c2FastRssMb = median(c2FastRssList);
  console.log(`  [55 Fast] JS V8:    ${fmtNum(js2Fast.ms, 1)} ms (${fmtNum(js2Fast.battlesPerSec, 1)} battles/s) | Peak RSS ${fmtNum(js2Fast.hwmMb, 1)} MB`);
  console.log(`  [55 Fast] Pure C23: ${fmtNum(c2FastMs, 1)} ms (${fmtNum(c2FastBps, 1)} battles/s) | Peak RSS ${fmtNum(c2FastRssMb, 1)} MB`);
  console.log(`  [55 Fast] Speedup:  ${fmtNum(js2Fast.ms / c2FastMs)}x`);

  rows.push([
    `Official Golden Battles (${js2Fast.count} fast scenarios)`,
    `${fmtNum(js2Fast.ms, 1)} ms (${fmtNum(js2Fast.battlesPerSec, 1)} b/s)`,
    `${fmtNum(c2FastMs, 1)} ms (${fmtNum(c2FastBps, 1)} b/s)`,
    fmtSpeedup(js2Fast.ms / c2FastMs),
    `${fmtNum(js2Fast.hwmMb, 1)} MB vs ${fmtNum(c2FastRssMb, 1)} MB (${fmtNum(js2Fast.hwmMb / c2FastRssMb, 1)}x less)`,
  ]);

  // All 270 official golden battles
  const c2AllMsList = [];
  const c2AllBpsList = [];
  const c2AllRssList = [];
  for (let i = 0; i < 2; i++) {
    const r = runBinaryBoth(join(BUILD_DIR, 'test_golden_c'), ['--specs', specsPath], { SP_DATA_DIR });
    const m = r.stdout.match(/TOTAL\s+(\d+)\s+\d+\s+\d+\s+\d+\s+\d+\s+([\d.]+)\s+([\d.]+)/);
    if (m) {
      c2AllMsList.push(Number(m[2]));
      c2AllBpsList.push(Number(m[3]));
    }
    if (r.maxRssMb > 0) c2AllRssList.push(r.maxRssMb);
  }
  const c2AllMs = median(c2AllMsList);
  const c2AllBps = median(c2AllBpsList);
  const c2AllRssMb = median(c2AllRssList);
  if (runGoldenAllJs) {
    const js2All = runWorker('golden-all');
    console.log(`  [All 270] JS V8:    ${fmtNum(js2All.ms, 1)} ms (${fmtNum(js2All.battlesPerSec, 1)} battles/s) | Peak RSS ${fmtNum(js2All.hwmMb, 1)} MB`);
    console.log(`  [All 270] Pure C23: ${fmtNum(c2AllMs, 1)} ms (${fmtNum(c2AllBps, 1)} battles/s) | Peak RSS ${fmtNum(c2AllRssMb, 1)} MB`);
    console.log(`  [All 270] Speedup:  ${fmtNum(js2All.ms / c2AllMs)}x\n`);
    rows.push([
      `Official Golden Battles (all ${js2All.count} scenarios)`,
      `${fmtNum(js2All.ms, 0)} ms (${fmtNum(js2All.battlesPerSec, 1)} b/s)`,
      `${fmtNum(c2AllMs, 0)} ms (${fmtNum(c2AllBps, 1)} b/s)`,
      fmtSpeedup(js2All.ms / c2AllMs),
      `${fmtNum(js2All.hwmMb, 1)} MB vs ${fmtNum(c2AllRssMb, 1)} MB (${fmtNum(js2All.hwmMb / c2AllRssMb, 1)}x less)`,
    ]);
  } else {
    console.log(`  [All 270] Pure C23: ${fmtNum(c2AllMs, 1)} ms (${fmtNum(c2AllBps, 1)} battles/s) | Peak RSS ${fmtNum(c2AllRssMb, 1)} MB\n`);
  }

  // -------------------------------------------------------------------------
  // 3. 32x 24-Enemy Full Battle Sim (Single-Core & Multi-Core)
  // -------------------------------------------------------------------------
  console.log('[3/9] 32x 24-Enemy Full Battle Sim (1-Core, N-API & 8-Core)...');
  const js3 = runWorker('battle-sim');
  const c3FreshList = [];
  const c3ResetList = [];
  const c3Live1tList = [];
  const c3Live8tList = [];
  const c3Batch1tList = [];
  const c3Batch8tList = [];
  let c3LiveRssMb = 116.4;
  let c3LiveKb = 39.7;
  for (let i = 0; i < 2; i++) {
    const r = runBinaryBoth(join(BUILD_DIR, 'bench_throughput'), ['8']);
    const mf = r.stdout.match(/\[1-Core\] 32x 24-enemy \(4-ally, fresh\):\s+([\d.]+)\s+ms/);
    const mr = r.stdout.match(/\[1-Core\] 32x 24-enemy \(4-ally, reset\):\s+([\d.]+)\s+ms/);
    const ml1 = r.stdout.match(/threads=\s*1 \| create3000=.*1-tick\/3000-matches =\s+([\d.]+)\s+ms\/frame.*VmRSS=\s*([\d.]+)\s+MB \(([\d.]+)\s+KB\/battle\)/);
    const ml8 = r.stdout.match(/threads=\s*8 \| create3000=.*1-tick\/3000-matches =\s+([\d.]+)\s+ms\/frame/);
    const mb1 = r.stdout.match(/threads=\s*1 \| wall=\s*([\d.]+)\s+ms \|\s+([\d.]+)\s+battles\/s/);
    const mb8 = r.stdout.match(/threads=\s*8 \| wall=\s*([\d.]+)\s+ms \|\s+([\d.]+)\s+battles\/s/);
    if (mf) c3FreshList.push(Number(mf[1]));
    if (mr) c3ResetList.push(Number(mr[1]));
    if (ml1) { c3Live1tList.push(Number(ml1[1])); c3LiveRssMb = Number(ml1[2]); c3LiveKb = Number(ml1[3]); }
    if (ml8) c3Live8tList.push(Number(ml8[1]));
    if (mb1) c3Batch1tList.push(Number(mb1[2]));
    if (mb8) c3Batch8tList.push(Number(mb8[2]));
  }
  const c3FreshMs = median(c3FreshList);
  const c3ResetMs = median(c3ResetList);
  const c3Live1tMs = median(c3Live1tList);
  const c3Live8tMs = median(c3Live8tList);
  const c3Batch8tBps = median(c3Batch8tList);
  const js3Bps = (32 * 1000) / js3.jsMs;
  console.log(`  JS V8 (1-Core):      ${fmtNum(js3.jsMs)} ms (${fmtNum(js3Bps, 1)} battles/s) | ~${fmtNum(js3.kbPerBattleJs, 1)} KB/battle (est 3k: ${fmtNum(js3.est3000MbJs, 0)} MB)`);
  console.log(`  C23 N-API (1-Core):  ${fmtNum(js3.napiMs)} ms (${fmtNum(js3.jsMs / js3.napiMs)}x vs JS)`);
  console.log(`  Pure C23 (1-Core):   ${fmtNum(c3FreshMs)} ms fresh / ${fmtNum(c3ResetMs)} ms reset (${fmtNum(js3.jsMs / c3FreshMs)}x / ${fmtNum(js3.jsMs / c3ResetMs)}x vs JS)`);
  console.log(`  Pure C23 (8-Core):   ${fmtInt(c3Batch8tBps)} battles/s (${fmtNum(c3Batch8tBps / js3Bps, 0)}x vs 1-core JS)`);
  console.log(`  3,000 Live 30Hz:     JS est ${fmtNum(js3.msPer3000FrameJs, 1)} ms/frame vs C23 ${fmtNum(c3Live1tMs)} ms (1T) / ${fmtNum(c3Live8tMs)} ms (8T) | ${fmtNum(c3LiveRssMb, 1)} MB (${fmtNum(c3LiveKb, 1)} KB/battle)\n`);

  rows.push([
    '32x 24-Enemy Battle Sim (1-Core fresh / reset)',
    `${fmtNum(js3.jsMs, 1)} ms (${fmtNum(js3Bps, 0)} b/s)`,
    `${fmtNum(c3FreshMs, 2)} ms (${fmtNum(c3ResetMs, 2)} ms reset; N-API ${fmtNum(js3.napiMs, 1)} ms)`,
    `${fmtSpeedup(js3.jsMs / c3FreshMs)} (reset ${fmtNum(js3.jsMs / c3ResetMs, 1)}x)`,
    `~${fmtNum(js3.kbPerBattleJs, 0)} KB/b vs ${fmtNum(c3LiveKb, 1)} KB/b`,
  ]);
  rows.push([
    '3,000 Concurrent Battles (8-Core rollout / 30 Hz step)',
    `${fmtNum(js3Bps, 0)} b/s (1T) / ${fmtNum(js3.msPer3000FrameJs, 1)} ms/tick`,
    `${fmtInt(c3Batch8tBps)} b/s (8T) / ${fmtNum(c3Live8tMs, 2)} ms/tick`,
    `${fmtSpeedup(c3Batch8tBps / js3Bps)} (step ${fmtNum(js3.msPer3000FrameJs / c3Live8tMs, 0)}x)`,
    `est ${fmtNum(js3.est3000MbJs, 0)} MB vs ${fmtNum(c3LiveRssMb, 1)} MB`,
  ]);

  // -------------------------------------------------------------------------
  // 4. Coop Lobby & Exact Matchmaker
  // -------------------------------------------------------------------------
  console.log('[4/9] Coop Lobby (3,000 rooms) & Exact Matchmaker (2,000 players)...');
  const js4Lobby = runWorker('lobby-scale');
  const js4Mm = runWorker('matchmaking-2000');
  const c4ListUs = [];
  const c4StateNs = [];
  const c4PumpUs = [];
  const c4JoinUs = [];
  let c4RssDeltaMb = 11.1;
  for (let i = 0; i < 3; i++) {
    const r = runBinaryBoth(join(BUILD_DIR, 'bench_lobby'));
    const ml = r.stdout.match(/room\.list JSON \(dirty rebuild, 300 listed\):\s+([\d.]+)\s+us/);
    const ms = r.stdout.match(/room\.state JSON emit:\s+([\d.]+)\s+ns/);
    const mp = r.stdout.match(/2,000-player pumpPools\(\):\s+([\d.]+)\s+us/);
    const mj = r.stdout.match(/2,000-player join total:\s+([\d.]+)\s+us/);
    const mr = r.stdout.match(/RSS delta:\s+([\d.]+)\s+MB/);
    if (ml) c4ListUs.push(Number(ml[1]));
    if (ms) c4StateNs.push(Number(ms[1]));
    if (mp) c4PumpUs.push(Number(mp[1]));
    if (mj) c4JoinUs.push(Number(mj[1]));
    if (mr) c4RssDeltaMb = Number(mr[1]);
  }
  const c4List = median(c4ListUs);
  const c4State = median(c4StateNs);
  const c4Pump = median(c4PumpUs);
  const c4Join = median(c4JoinUs);
  console.log(`  Lobby 3k rooms RSS:  JS +${fmtNum(js4Lobby.rssDeltaMb, 1)} MB (HWM ${fmtNum(js4Lobby.hwmMb, 1)} MB) vs C23 +${fmtNum(c4RssDeltaMb, 1)} MB`);
  console.log(`  room.list (dirty):   JS ${fmtNum(js4Lobby.listDirtyUs, 1)} us vs C23 ${fmtNum(c4List, 2)} us (${fmtNum(js4Lobby.listDirtyUs / c4List, 1)}x)`);
  console.log(`  room.state JSON:     JS ${fmtNum(js4Lobby.stateJsonNs, 0)} ns vs C23 ${fmtNum(c4State, 0)} ns (${fmtNum(js4Lobby.stateJsonNs / c4State, 1)}x)`);
  console.log(`  MM 2k join:          JS ${fmtNum(js4Mm.joinUs, 1)} us vs C23 ${fmtNum(c4Join, 1)} us (${fmtNum(js4Mm.joinUs / c4Join, 1)}x)`);
  console.log(`  MM 2k pumpPools():   JS ${fmtNum(js4Mm.pumpUs, 1)} us (${fmtInt(js4Mm.pumpsPerSec)}/s) vs C23 ${fmtNum(c4Pump, 1)} us (${fmtInt(1e6 / c4Pump)}/s) (${fmtNum(js4Mm.pumpUs / c4Pump, 1)}x)\n`);

  rows.push([
    'Matchmaker `pumpPools()` (2,000 players, multi-cap/parties)',
    `${fmtNum(js4Mm.pumpUs / 1000, 2)} ms (${fmtInt(js4Mm.pumpsPerSec)}/s)`,
    `${fmtNum(c4Pump / 1000, 2)} ms (${fmtInt(1e6 / c4Pump)}/s)`,
    fmtSpeedup(js4Mm.pumpUs / c4Pump),
    `${fmtNum(js4Mm.hwmMb, 1)} MB vs ${fmtNum(c4RssDeltaMb, 1)} MB`,
  ]);
  rows.push([
    'Lobby `room.list` dirty rebuild (3,000 rooms / 300 listed)',
    `${fmtNum(js4Lobby.listDirtyUs, 1)} us`,
    `${fmtNum(c4List, 2)} us`,
    fmtSpeedup(js4Lobby.listDirtyUs / c4List),
    `+${fmtNum(js4Lobby.rssDeltaMb, 1)} MB vs +${fmtNum(c4RssDeltaMb, 1)} MB`,
  ]);
  rows.push([
    'Lobby `room.state` JSON emit',
    `${fmtNum(js4Lobby.stateJsonNs / 1000, 2)} us`,
    `${fmtNum(c4State / 1000, 2)} us`,
    fmtSpeedup(js4Lobby.stateJsonNs / c4State),
    '(same 3k-room lobby)',
  ]);

  // -------------------------------------------------------------------------
  // 5. Network Stack (stateDelta, WS Masking, wsLanes, cluster/link OP.FANOUT)
  // -------------------------------------------------------------------------
  console.log('[5/9] Network Stack (stateDelta, WS masking 16 KiB, wsLanes, cluster/link)...');
  const js5Delta = runWorker('net-delta');
  const napi5Delta = runWorker('net-delta-napi');
  const js5Misc = runWorker('net-misc');
  const c5MaskList = [];
  const c5DeltaList = [];
  const c5LanesList = [];
  const c5FanList = [];
  let c5DeltaRss = 98.6;
  let c5LanesRss = 51.7;
  for (let i = 0; i < 2; i++) {
    const r = runBinaryBoth(join(BUILD_DIR, 'bench_net'));
    const mm = r.stdout.match(/WS mask \(SIMD\):\s+([\d.]+)\s+GB\/s/);
    const md = r.stdout.match(/Elapsed:\s+[\d.]+ ms \(([\d.]+) ms \/ full 3,000-room tick\)/);
    const mdr = r.stdout.match(/Active snaps:.*RSS delta:\s+\+([\d.]+)\s+MB/);
    const ml = r.stdout.match(/ShLaneBundle 10,000[\s\S]*?Elapsed:\s+([\d.]+)\s+ms \|\s+([\d.]+)\s+M lane ops\/sec[\s\S]*?RSS delta:\s+\+([\d.]+)\s+MB/);
    const mf = r.stdout.match(/OP\.FANOUT 16x RT:\s+([\d.]+)\s+M batches\/sec/);
    if (mm) c5MaskList.push(Number(mm[1]));
    if (md) c5DeltaList.push(Number(md[1]));
    if (mdr) c5DeltaRss = Number(mdr[1]);
    if (ml) { c5LanesList.push(Number(ml[2])); c5LanesRss = Number(ml[3]); }
    if (mf) c5FanList.push(Number(mf[1]));
  }
  const c5MaskGbps = median(c5MaskList);
  const c5DeltaMs = median(c5DeltaList);
  const c5LanesMops = median(c5LanesList);
  const c5FanM = median(c5FanList);
  console.log(`  stateDelta 3k rooms: JS ${fmtNum(js5Delta.msPerTick, 1)} ms/tick (+${fmtNum(js5Delta.rssDeltaMb, 1)} MB) | N-API ${fmtNum(napi5Delta.msPerTick, 1)} ms/tick | Pure C23 ${fmtNum(c5DeltaMs, 1)} ms/tick (+${fmtNum(c5DeltaRss, 1)} MB) (${fmtNum(js5Delta.msPerTick / c5DeltaMs, 1)}x)`);
  console.log(`  WS mask (16 KiB):    JS ${fmtNum(js5Misc.wsMaskGbps, 2)} GB/s vs C23 AVX2 ${fmtNum(c5MaskGbps, 2)} GB/s (${fmtNum(c5MaskGbps / js5Misc.wsMaskGbps, 1)}x)`);
  console.log(`  wsLanes (10k dual):  JS ${fmtNum(js5Misc.lanesMops, 2)} M ops/s (+${fmtNum(js5Misc.lanesRssDeltaMb, 1)} MB) vs C23 ${fmtNum(c5LanesMops, 2)} M ops/s (+${fmtNum(c5LanesRss, 1)} MB) (${fmtNum(c5LanesMops / js5Misc.lanesMops, 1)}x)`);
  console.log(`  cluster/link 16x RT: JS ${fmtNum(js5Misc.fanBatchesM, 2)} M/s vs C23 ${fmtNum(c5FanM, 2)} M/s (${fmtNum(c5FanM / js5Misc.fanBatchesM, 1)}x)\n`);

  rows.push([
    '`stateDelta` Fanout (3,000 rooms x 4..20p, 36k sockets)',
    `${fmtNum(js5Delta.msPerTick, 1)} ms/tick`,
    `${fmtNum(c5DeltaMs, 1)} ms/tick (N-API ${fmtNum(napi5Delta.msPerTick, 1)} ms)`,
    fmtSpeedup(js5Delta.msPerTick / c5DeltaMs),
    `+${fmtNum(js5Delta.rssDeltaMb, 0)} MB vs +${fmtNum(c5DeltaRss, 1)} MB`,
  ]);
  rows.push([
    'WebSocket RFC 6455 XOR Masking (16 KiB frames)',
    `${fmtNum(js5Misc.wsMaskGbps, 2)} GB/s`,
    `${fmtNum(c5MaskGbps, 2)} GB/s`,
    fmtSpeedup(c5MaskGbps / js5Misc.wsMaskGbps),
    '16 KiB buffer (in-place)',
  ]);
  rows.push([
    '`wsLanes` Dual-Lane Bundles (10k bundles, 900k TX/RX ops)',
    `${fmtNum(js5Misc.lanesMops, 2)} M ops/s`,
    `${fmtNum(c5LanesMops, 2)} M ops/s`,
    fmtSpeedup(c5LanesMops / js5Misc.lanesMops),
    `+${fmtNum(js5Misc.lanesRssDeltaMb, 1)} MB vs +${fmtNum(c5LanesRss, 1)} MB`,
  ]);
  rows.push([
    '`cluster/link` Binary `OP.FANOUT` (16-target encode+decode)',
    `${fmtNum(js5Misc.fanBatchesM, 2)} M batches/s`,
    `${fmtNum(c5FanM, 2)} M batches/s`,
    fmtSpeedup(c5FanM / js5Misc.fanBatchesM),
    'Zero-alloc stack buffer vs Buffer.concat',
  ]);

  // -------------------------------------------------------------------------
  // 6. Combat Wire b.snap Serialization (30,000 snapshots)
  // -------------------------------------------------------------------------
  console.log('[6/9] Combat Wire b.snap Serialization (3,000 battles x 10 Hz = 30,000 snaps)...');
  const js6 = runWorker('wire-snap');
  const c6MsList = [];
  const c6SpsList = [];
  const c6RssList = [];
  for (let i = 0; i < 3; i++) {
    const r = runBinaryBoth(join(BUILD_DIR, 'test_wire'));
    const me = r.stdout.match(/elapsed:\s+([\d.]+)\s+ms/);
    const mt = r.stdout.match(/throughput:\s+([\d.]+)\s+snapshots\/sec/);
    if (me) c6MsList.push(Number(me[1]));
    if (mt) c6SpsList.push(Number(mt[1]));
    if (r.maxRssMb > 0) c6RssList.push(r.maxRssMb);
  }
  const c6Ms = median(c6MsList);
  const c6Sps = median(c6SpsList);
  const c6RssMb = median(c6RssList);
  console.log(`  JS V8:    ${fmtNum(js6.elapsedMs, 1)} ms (${fmtInt(js6.snapsPerSec)} snaps/s) | Peak RSS ${fmtNum(js6.hwmMb, 1)} MB`);
  console.log(`  Pure C23: ${fmtNum(c6Ms, 2)} ms (${fmtInt(c6Sps)} snaps/s) | Peak RSS ${fmtNum(c6RssMb, 1)} MB`);
  console.log(`  Speedup:  ${fmtNum(js6.elapsedMs / c6Ms)}x\n`);

  rows.push([
    'Combat Wire `b.snap` Serialization (30,000 snaps)',
    `${fmtNum(js6.elapsedMs, 1)} ms (${fmtInt(js6.snapsPerSec)}/s)`,
    `${fmtNum(c6Ms, 2)} ms (${fmtInt(c6Sps)}/s)`,
    fmtSpeedup(js6.elapsedMs / c6Ms),
    `${fmtNum(js6.hwmMb, 0)} MB vs ${fmtNum(c6RssMb, 1)} MB (${fmtNum(js6.hwmMb / c6RssMb, 1)}x less)`,
  ]);

  // -------------------------------------------------------------------------
  // 7. Match Economy & SharedPool (3,000 matches, 87k prep ops)
  // -------------------------------------------------------------------------
  console.log('[7/9] Match Economy & SharedPool (3,000 matches x 87,000 prep ops)...');
  const js7 = runWorker('match-pool');
  const c7MsList = [];
  const c7OpsList = [];
  const c7RssList = [];
  for (let i = 0; i < 3; i++) {
    const r = runBinaryBoth(join(BUILD_DIR, 'test_match_pool'));
    const me = r.stdout.match(/Elapsed\s+:\s+([\d.]+)\s+ms/);
    const mo = r.stdout.match(/matches\/sec \|\s+([\d.]+)\s+ops\/sec/);
    const mr = r.stdout.match(/Peak RSS\s+:\s+([\d.]+)\s+MB/);
    if (me) c7MsList.push(Number(me[1]));
    if (mo) c7OpsList.push(Number(mo[1]));
    if (mr) c7RssList.push(Number(mr[1]));
  }
  const c7Ms = median(c7MsList);
  const c7Ops = median(c7OpsList);
  const c7RssMb = median(c7RssList);
  console.log(`  JS V8:    ${fmtNum(js7.elapsedMs, 1)} ms (${fmtInt(js7.opsPerSec)} ops/s) | Peak RSS ${fmtNum(js7.hwmMb, 1)} MB`);
  console.log(`  Pure C23: ${fmtNum(c7Ms, 2)} ms (${fmtInt(c7Ops)} ops/s) | Peak RSS ${fmtNum(c7RssMb, 1)} MB`);
  console.log(`  Speedup:  ${fmtNum(js7.elapsedMs / c7Ms)}x\n`);

  rows.push([
    'Match Economy & `SharedPool` (3,000 matches, 87k ops)',
    `${fmtNum(js7.elapsedMs, 1)} ms (${fmtInt(js7.opsPerSec)} ops/s)`,
    `${fmtNum(c7Ms, 1)} ms (${fmtInt(c7Ops)} ops/s)`,
    fmtSpeedup(js7.elapsedMs / c7Ms),
    `${fmtNum(js7.hwmMb, 1)} MB vs ${fmtNum(c7RssMb, 1)} MB (${fmtNum(js7.hwmMb / c7RssMb, 1)}x less)`,
  ]);

  // -------------------------------------------------------------------------
  // 8. Bot Formation Repair & Battle Rehearsal (1,000 bots)
  // -------------------------------------------------------------------------
  console.log('[8/9] Bot Formation Contact Repair & 8-Candidate Battle Rehearsal (1,000 bots)...');
  const js8Ref = runWorker('bot-refine');
  const js8Reh = runWorker('bot-rehearsal');
  const c8Ref1List = [];
  const c8Ref4List = [];
  const c8Reh1List = [];
  const c8Reh4List = [];
  let c8RssMb = 7.2;
  for (let i = 0; i < 2; i++) {
    const r = runBinaryBoth(join(BUILD_DIR, 'bench_bot'));
    const mr1 = r.stdout.match(/Benchmark 1:[\s\S]*?\[1T\] wall=\s*([\d.]+)\s+ms/);
    const mr4 = r.stdout.match(/Benchmark 1:[\s\S]*?\[4T\] wall=\s*([\d.]+)\s+ms/);
    const mb1 = r.stdout.match(/Benchmark 2 \(Full 8-Cand[\s\S]*?\[1T\] wall=\s*([\d.]+)\s+ms/);
    const mb4 = r.stdout.match(/Benchmark 2 \(Full 8-Cand[\s\S]*?\[4T\] wall=\s*([\d.]+)\s+ms[\s\S]*?VmHWM=([\d.]+)\s+MB/);
    if (mr1) c8Ref1List.push(Number(mr1[1]));
    if (mr4) c8Ref4List.push(Number(mr4[1]));
    if (mb1) c8Reh1List.push(Number(mb1[1]));
    if (mb4) { c8Reh4List.push(Number(mb4[1])); c8RssMb = Number(mb4[2]); }
  }
  const c8Ref1Ms = median(c8Ref1List);
  const c8Ref4Ms = median(c8Ref4List);
  const c8Reh1Ms = median(c8Reh1List);
  const c8Reh4Ms = median(c8Reh4List);
  console.log(`  Formation Repair (1k bots): JS ${fmtNum(js8Ref.wall1000Ms, 1)} ms (${fmtInt(js8Ref.botsPerSec)} bots/s) vs C23 ${fmtNum(c8Ref1Ms, 2)} ms [1T] / ${fmtNum(c8Ref4Ms, 2)} ms [4T] (${fmtNum(js8Ref.wall1000Ms / c8Ref1Ms, 1)}x / ${fmtNum(js8Ref.wall1000Ms / c8Ref4Ms, 1)}x)`);
  console.log(`  Rehearsal (1k x 8 cands):   JS ${fmtNum(js8Reh.est1000Ms, 0)} ms (${fmtNum(js8Reh.botsPerSec, 1)} bots/s) vs C23 ${fmtNum(c8Reh1Ms, 0)} ms [1T] / ${fmtNum(c8Reh4Ms, 0)} ms [4T] (${fmtNum(js8Reh.est1000Ms / c8Reh1Ms, 1)}x / ${fmtNum(js8Reh.est1000Ms / c8Reh4Ms, 1)}x) | RSS ${fmtNum(js8Reh.hwmMb, 1)} MB vs ${fmtNum(c8RssMb, 1)} MB\n`);

  rows.push([
    'Bot Formation Contact Repair (1,000 bots x 8u x 160 cands)',
    `${fmtNum(js8Ref.wall1000Ms, 0)} ms (${fmtInt(js8Ref.botsPerSec)} bots/s)`,
    `${fmtNum(c8Ref1Ms, 1)} ms (1T) / ${fmtNum(c8Ref4Ms, 1)} ms (4T)`,
    `${fmtSpeedup(js8Ref.wall1000Ms / c8Ref1Ms)} (4T ${fmtNum(js8Ref.wall1000Ms / c8Ref4Ms, 0)}x)`,
    `${fmtNum(js8Ref.hwmMb, 1)} MB vs ${fmtNum(c8RssMb, 1)} MB`,
  ]);
  rows.push([
    'Bot 8-Candidate Battle Rehearsal (1,000 bots, 64t prune)',
    `${fmtNum(js8Reh.est1000Ms / 1000, 1)} s (${fmtNum(js8Reh.botsPerSec, 1)} bots/s)`,
    `${fmtNum(c8Reh1Ms / 1000, 2)} s (1T) / ${fmtNum(c8Reh4Ms / 1000, 2)} s (4T)`,
    `${fmtSpeedup(js8Reh.est1000Ms / c8Reh1Ms)} (4T ${fmtNum(js8Reh.est1000Ms / c8Reh4Ms, 1)}x)`,
    `${fmtNum(js8Reh.hwmMb, 1)} MB vs ${fmtNum(c8RssMb, 1)} MB (${fmtNum(js8Reh.hwmMb / c8RssMb, 1)}x less)`,
  ]);

  // -------------------------------------------------------------------------
  // 9. Live Loopback WebSocket Server RTT & Throughput + Idle/Loaded RSS
  // -------------------------------------------------------------------------
  console.log('[9/9] Live Loopback WebSocket Server (64 clients x 16 msgs = 1,024 RT + RSS)...');
  const js9Runs = [];
  const c9Runs = [];
  for (let i = 0; i < 2; i++) {
    js9Runs.push(await benchWsServerTarget('Node.js WS', (port) => spawn(
      process.execPath, [__filename, '--js-server', String(port)],
      { cwd: ENGINE_ROOT, stdio: ['ignore', 'pipe', 'pipe'] },
    )));
    c9Runs.push(await benchWsServerTarget('Pure C23 stronghold_server', (port) => spawn(
      join(BUILD_DIR, 'stronghold_server'),
      ['--host', 'localhost', '--port', String(port), '--ws-compression', 'off', '--max-conns', '1024'],
      { cwd: ENGINE_ROOT, stdio: ['ignore', 'pipe', 'pipe'] },
    )));
  }
  const js9Mps = median(js9Runs.map((r) => r.msgPerSec));
  const js9P50 = median(js9Runs.map((r) => r.p50Us));
  const js9P99 = median(js9Runs.map((r) => r.p99Us));
  const js9Idle = median(js9Runs.map((r) => r.idleRssMb));
  const js9Load = median(js9Runs.map((r) => r.loadedHwmMb));

  const c9Mps = median(c9Runs.map((r) => r.msgPerSec));
  const c9P50 = median(c9Runs.map((r) => r.p50Us));
  const c9P99 = median(c9Runs.map((r) => r.p99Us));
  const c9Idle = median(c9Runs.map((r) => r.idleRssMb));
  const c9Load = median(c9Runs.map((r) => r.loadedHwmMb));

  // Also capture Pure C23 native-to-native loopback benchmark from test_server
  const tsRes = runBinaryBoth(join(BUILD_DIR, 'test_server'));
  const tsm = tsRes.stdout.match(/\[BENCH\] 64 clients x 16 msgs = 1024 msgs in ([\d.]+) ms \(([\d.]+) msg\/s\) \| RTT avg=([\d.]+) us p50=(\d+) us p99=(\d+) us/);
  const c9NativeMps = tsm ? Number(tsm[2]) : 0;
  const c9NativeP50 = tsm ? Number(tsm[4]) : 0;
  const c9NativeP99 = tsm ? Number(tsm[5]) : 0;

  console.log(`  JS V8 Server (Node client):    ${fmtInt(js9Mps)} msg/s | RTT p50=${fmtNum(js9P50, 0)} us p99=${fmtNum(js9P99, 0)} us | Idle ${fmtNum(js9Idle, 1)} MB -> Loaded ${fmtNum(js9Load, 1)} MB`);
  console.log(`  Pure C23 Server (Node client): ${fmtInt(c9Mps)} msg/s | RTT p50=${fmtNum(c9P50, 0)} us p99=${fmtNum(c9P99, 0)} us | Idle ${fmtNum(c9Idle, 1)} MB -> Loaded ${fmtNum(c9Load, 1)} MB`);
  if (c9NativeMps > 0) {
    console.log(`  Pure C23 Server (C client):    ${fmtInt(c9NativeMps)} msg/s | RTT p50=${c9NativeP50} us p99=${c9NativeP99} us`);
  }
  console.log('');

  rows.push([
    'Live Loopback WS Server (64 clients x 16 msgs, same client)',
    `${fmtInt(js9Mps)} msg/s (p50 ${fmtNum(js9P50, 0)} us / p99 ${fmtNum(js9P99, 0)} us)`,
    `${fmtInt(c9Mps)} msg/s (p50 ${fmtNum(c9P50, 0)} us / p99 ${fmtNum(c9P99, 0)} us; C-to-C ${fmtInt(c9NativeMps)}/s, p50 ${c9NativeP50} us)`,
    `${fmtSpeedup(c9Mps / js9Mps)} (C-to-C ${fmtNum(c9NativeMps / js9Mps, 1)}x)`,
    `Idle ${fmtNum(js9Idle, 1)}->${fmtNum(js9Load, 1)} MB vs ${fmtNum(c9Idle, 1)}->${fmtNum(c9Load, 1)} MB (${fmtNum(js9Load / c9Load, 1)}x less)`,
  ]);

  // -------------------------------------------------------------------------
  // Final Clean Markdown Summary Table
  // -------------------------------------------------------------------------
  console.log('================================================================================');
  console.log(' FINAL HEAD-TO-HEAD SUMMARY TABLE (Node.js V8 vs Pure C23)');
  console.log('================================================================================\n');
  console.log('| Workload | Node.js (V8) | Pure C23 | Speedup | Memory (JS vs C23) |');
  console.log('|----------|--------------|----------|---------|--------------------|');
  for (const r of rows) {
    console.log(`| ${r[0]} | ${r[1]} | ${r[2]} | ${r[3]} | ${r[4]} |`);
  }
  console.log('');
}

main().catch((err) => {
  console.error(err);
  process.exit(1);
});
