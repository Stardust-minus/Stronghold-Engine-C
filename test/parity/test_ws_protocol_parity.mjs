#!/usr/bin/env node
// Node.js Reference vs Pure-C23 WebSocket Protocol Schema Parity Test
// Runs both servers side-by-side and verifies critical wire contracts match.
//
// Usage:
//   SP_REF_DIR=/path/to/reference-server node test/parity/test_ws_protocol_parity.mjs

import { spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = path.resolve(__dirname, '../..');
const C_BIN = process.env.C_BIN || path.join(REPO_ROOT, 'build/stronghold_server');
const REF_DIR = process.env.SP_REF_DIR || '';
const PORT_JS = Number(process.env.PARITY_PORT_JS || 19431);
const PORT_C = Number(process.env.PARITY_PORT_C || 19432);

if (!REF_DIR || !fs.existsSync(path.join(REF_DIR, 'server/index.js'))) {
  console.error('ERROR: Set SP_REF_DIR to a valid reference server directory');
  process.exit(2);
}

const jsSrv = spawn('node', ['server/index.js'], {
  cwd: REF_DIR,
  env: { ...process.env, PORT: String(PORT_JS), HOST: '127.0.0.1', NO_OPEN: '1' },
  stdio: ['ignore', 'pipe', 'pipe']
});
const cSrv = spawn(C_BIN, [
  '--port', String(PORT_C), '--host', '127.0.0.1',
  '--repo', REF_DIR, '--data', path.join(REF_DIR, 'data'), '--threads', '4'
], { cwd: REPO_ROOT, stdio: ['ignore', 'pipe', 'pipe'] });

async function waitHealth(port, ms = 15000) {
  const t0 = Date.now();
  while (Date.now() - t0 < ms) {
    try { if ((await fetch(`http://127.0.0.1:${port}/healthz`)).ok) return; } catch {}
    await new Promise(r => setTimeout(r, 100));
  }
  throw new Error(`Timeout waiting for port ${port}`);
}

function connectWs(port) {
  return new Promise((resolve, reject) => {
    const ws = new WebSocket(`ws://127.0.0.1:${port}/ws`);
    const msgs = [];
    ws.addEventListener('message', ev => { try { msgs.push(JSON.parse(String(ev.data))); } catch {} });
    ws.addEventListener('open', () => resolve({
      ws, msgs,
      send(o) { ws.send(JSON.stringify(o)); },
      async waitFor(pred, ms = 8000) {
        const t0 = Date.now();
        while (Date.now() - t0 < ms) {
          for (let i = msgs.length - 1; i >= 0; i--) if (pred(msgs[i])) return msgs[i];
          await new Promise(r => setTimeout(r, 20));
        }
        return null;
      },
      latest(t) { return msgs.filter(m => m.t === t).at(-1); },
      clear() { msgs.length = 0; }
    }));
    ws.addEventListener('error', reject);
  });
}

let passed = 0;
const failures = [];
function check(cond, msg) {
  if (!cond) { failures.push(msg); console.error(`  [FAIL] ${msg}`); }
  else { passed++; console.log(`  [PASS] ${msg}`); }
}

function typeOf(v) { return v === null ? 'null' : Array.isArray(v) ? 'array' : typeof v; }

function assertKeysAndTypes(label, jsObj, cObj, keys) {
  for (const k of keys) {
    const tj = typeOf(jsObj?.[k]);
    const tc = typeOf(cObj?.[k]);
    check(tj === tc, `${label}.${k} type parity (JS=${tj} vs C=${tc})`);
  }
}

try {
  await Promise.all([waitHealth(PORT_JS), waitHealth(PORT_C)]);
  const j = await connectWs(PORT_JS);
  const c = await connectWs(PORT_C);

  console.log('\n=== PARITY 1: welcome ===');
  j.send({ t: 'hello', name: 'ParityUser', rid: 1 });
  c.send({ t: 'hello', name: 'ParityUser', rid: 1 });
  const [jw, cw] = await Promise.all([j.waitFor(m => m.t === 'welcome'), c.waitFor(m => m.t === 'welcome')]);
  assertKeysAndTypes('welcome', jw, cw, ['t', 'playerId', 'token', 'name', 'serverNow', 'version', 'resumed', 'diyKitted', 'content', 'versions', 'queueRules']);
  check(cw.diyKitted.length >= jw.diyKitted.length, `welcome.diyKitted coverage C=${cw.diyKitted.length} >= JS=${jw.diyKitted.length}`);

  console.log('\n=== PARITY 2: error envelope ===');
  j.clear(); c.clear();
  j.send({ t: 'room.start', rid: 2 });
  c.send({ t: 'room.start', rid: 2 });
  const [je, ce] = await Promise.all([j.waitFor(m => m.t === 'error'), c.waitFor(m => m.t === 'error')]);
  check(je?.t === ce?.t && je?.code === ce?.code, `error parity JS=(${je?.t},${je?.code}) vs C=(${ce?.t},${ce?.code})`);

  console.log('\n=== PARITY 3: room.state (solo FUNNY vanilla) ===');
  j.clear(); c.clear();
  j.send({ t: 'room.create', mode: 'solo', difficulty: 'FUNNY', version: 'act2autochess', rid: 3 });
  c.send({ t: 'room.create', mode: 'solo', difficulty: 'FUNNY', version: 'act2autochess', rid: 3 });
  const [jr, cr] = await Promise.all([j.waitFor(m => m.t === 'room.state'), c.waitFor(m => m.t === 'room.state')]);
  assertKeysAndTypes('room.state', jr, cr, ['t', 'code', 'hostId', 'mode', 'difficulty', 'aiPicksLast', 'inMatch', 'source', 'experimental', 'revival', 'seats', 'spectators', 'content']);
  check(('version' in jr) === ('version' in cr), `vanilla room.state omits version identically (JS=${'version' in jr}, C=${'version' in cr})`);

  if (jr?.content?.cs) j.send({ t: 'room.contentReady', cs: jr.content.cs });
  await new Promise(r => setTimeout(r, 100));

  console.log('\n=== PARITY 4: INFO_CHECK m.public ===');
  j.clear(); c.clear();
  j.send({ t: 'room.start', rid: 4 });
  c.send({ t: 'room.start', rid: 4 });
  const [jp1, cp1] = await Promise.all([
    j.waitFor(m => m.t === 'm.public' && m.phase === 'INFO_CHECK'),
    c.waitFor(m => m.t === 'm.public' && m.phase === 'INFO_CHECK')
  ]);
  assertKeysAndTypes('INFO_CHECK.pub', jp1, cp1, ['phase', 'lastRound', 'hiddenRound', 'stageId', 'bossId', 'factions', 'disabledBonds', 'drawnDisabledBonds', 'bannedChess', 'speedVote', 'fields', 'deadline']);
  check(jp1.lastRound === cp1.lastRound && jp1.stageId === cp1.stageId && jp1.hiddenRound === cp1.hiddenRound,
    `FUNNY setup parity: lastRound=${cp1.lastRound} stageId=${cp1.stageId} hiddenRound=${cp1.hiddenRound}`);
  check(jp1.factions.length === cp1.factions.length && cp1.disabledBonds.length > 0 && cp1.bannedChess.length > 0,
    `factions(${cp1.factions.length}) disabledBonds(${cp1.disabledBonds.length}) bannedChess(${cp1.bannedChess.length}) populated`);
  assertKeysAndTypes('speedVote', jp1.speedVote, cp1.speedVote, ['agreed', 'voters', 'ids', 'need', 'next', 'on', 'speed']);

  console.log('\n=== PARITY 5: BAND_DRAFT & PREP m.private ===');
  j.send({ t: 'g.infoReady', rid: 5 });
  c.send({ t: 'g.infoReady', rid: 5 });
  const [jp2, cp2] = await Promise.all([
    j.waitFor(m => m.t === 'm.public' && m.phase === 'BAND_DRAFT'),
    c.waitFor(m => m.t === 'm.public' && m.phase === 'BAND_DRAFT')
  ]);
  check(jp2.draft?.untimed === cp2.draft?.untimed && jp2.deadline === cp2.deadline,
    `BAND_DRAFT solo untimed=${cp2.draft?.untimed} deadline=${cp2.deadline}`);

  j.send({ t: 'g.band', bandId: 'band_amiya', rid: 6 });
  c.send({ t: 'g.band', bandId: 'band_amiya', rid: 6 });
  await j.waitFor(m => m.t === 'm.public' && (m.phase === 'CUSTOM_CHECK' || m.phase === 'PREP'), 5000);
  if (j.latest('m.public')?.phase === 'CUSTOM_CHECK') j.send({ t: 'g.diyBring', slots: [] });

  const [jp3, cp3] = await Promise.all([
    j.waitFor(m => m.t === 'm.public' && m.phase === 'PREP', 8000),
    c.waitFor(m => m.t === 'm.public' && m.phase === 'PREP', 8000)
  ]);
  await new Promise(r => setTimeout(r, 300));
  const jpr = j.latest('m.private');
  const cpr = c.latest('m.private');
  assertKeysAndTypes('PREP.priv', jpr, cpr, ['lp', 'funds', 'hand', 'board', 'shop', 'nextEnemies', 'layerForecast', 'diyBring']);
  check(jpr.funds === cpr.funds && jpr.lp === cpr.lp && jpr.hand.length === cpr.hand.length && jpr.shop.slots.length === cpr.shop.slots.length,
    `PREP initial state exact parity: funds=${cpr.funds} lp=${cpr.lp} hand=${cpr.hand.length} slots=${cpr.shop.slots.length}`);
  check(cpr.nextEnemies.length > 0 && typeof cpr.nextEnemies[0].enemyKey === 'string',
    `PREP nextEnemies populated (${cpr.nextEnemies.length}, first=${cpr.nextEnemies[0]?.enemyKey})`);

  console.log('\n=== PARITY 6: g.buy, deploy, boardOps, prepMapChars, effects, m.unitStats, m.emote & COMBAT m.damage ===');
  assertKeysAndTypes('effects[0]', jpr.effects?.[0], cpr.effects?.[0], ['id', 'name', 'desc', 'iconKind', 'iconId']);
  check(cpr.effects?.[0]?.name === jpr.effects?.[0]?.name && (cpr.effects?.[0]?.desc || '').length > 4,
    `Band effect name/desc parity: C="${cpr.effects?.[0]?.name}" vs JS="${jpr.effects?.[0]?.name}"`);
  check(Array.isArray(jpr.prepMapChars) && Array.isArray(cpr.prepMapChars) && jpr.prepMapChars.length === cpr.prepMapChars.length,
    `prepMapChars count parity JS=${jpr.prepMapChars?.length} vs C=${cpr.prepMapChars?.length}`);

  j.clear(); c.clear();
  j.send({ t: 'g.emote', id: 'autochess_battle_noproblem', rid: 61 });
  c.send({ t: 'g.emote', id: 'autochess_battle_noproblem', rid: 61 });
  const [jem, cem] = await Promise.all([j.waitFor(m => m.t === 'm.emote', 3000), c.waitFor(m => m.t === 'm.emote', 3000)]);
  assertKeysAndTypes('m.emote', jem, cem, ['t', 'playerId', 'id']);
  check(jem?.id === cem?.id, `m.emote id parity JS=${jem?.id} vs C=${cem?.id}`);

  j.clear(); c.clear();
  j.send({ t: 'g.buy', slot: 0, rid: 7 });
  c.send({ t: 'g.buy', slot: 0, rid: 7 });
  await new Promise(r => setTimeout(r, 250));
  const jh0 = j.latest('m.private')?.hand?.find(Boolean);
  const ch0 = c.latest('m.private')?.hand?.find(Boolean);
  assertKeysAndTypes('hand[0]', jh0, ch0, ['uid', 'kind', 'id', 'golden', 'tier', 'items', 'count', 'ownerUid']);

  // Deploy to legal road tile (10, 4) on act1autochess_m01 (buildable: ALL) and compare boardOps + m.unitStats!
  j.clear(); c.clear();
  j.send({ t: 'g.move', uid: jh0.uid, to: { area: 'board', row: 10, col: 4 }, dir: 'RIGHT', rid: 71 });
  c.send({ t: 'g.move', uid: ch0.uid, to: { area: 'board', row: 10, col: 4 }, dir: 'RIGHT', rid: 71 });
  await new Promise(r => setTimeout(r, 250));
  const jbo = j.latest('m.private')?.boardOps;
  const cbo = c.latest('m.private')?.boardOps;
  check(Array.isArray(jbo) && Array.isArray(cbo) && jbo.length >= 1 && cbo.length >= 1,
    `boardOps populated after deploy JS=${jbo?.length} C=${cbo?.length}`);

  j.clear(); c.clear();
  j.send({ t: 'g.unitStats', seq: 3, rid: 72 });
  c.send({ t: 'g.unitStats', seq: 3, rid: 72 });
  const [jus, cus] = await Promise.all([j.waitFor(m => m.t === 'm.unitStats', 3000), c.waitFor(m => m.t === 'm.unitStats', 3000)]);
  assertKeysAndTypes('m.unitStats', jus, cus, ['t', 'seq', 'round', 'units']);
  assertKeysAndTypes('m.unitStats.units[0]', jus?.units?.[0], cus?.units?.[0],
    ['id', 'uid', 'defId', 'hp', 'alive', 'maxHp', 'atk', 'def', 'res', 'interval', 'blockCnt', 'moveSpeed', 'base', 'dir', 'silenced']);
  assertKeysAndTypes('m.unitStats.units[0].base', jus?.units?.[0]?.base, cus?.units?.[0]?.base,
    ['maxHp', 'atk', 'def', 'res', 'interval', 'blockCnt', 'moveSpeed']);

  j.clear(); c.clear();
  j.send({ t: 'g.ready', ready: true, rid: 8 });
  c.send({ t: 'g.ready', ready: true, rid: 8 });
  const [jd, cd] = await Promise.all([
    j.waitFor(m => m.t === 'm.damage', 6000),
    c.waitFor(m => m.t === 'm.damage', 6000)
  ]);
  assertKeysAndTypes('m.damage', jd, cd, ['t', 'matchId', 'round', 'phase', 'status', 'owners', 'available']);

  j.ws.close(); c.ws.close();
  console.log(`\n========================================`);
  console.log(`WS PROTOCOL PARITY SUMMARY: ${passed} passed, ${failures.length} failed`);
  console.log(`========================================`);
  if (failures.length > 0) process.exitCode = 1;
} finally {
  jsSrv.kill('SIGTERM');
  cSrv.kill('SIGTERM');
}
