#!/usr/bin/env node
// Comprehensive End-to-End Protocol, Gameplay, Coop, Boss & Reconnect Test Suite
// Drives the compiled pure-C23 stronghold_server binary with real GameData.
//
// Usage:
//   SP_DATA_DIR=/path/to/data SP_PUBLIC_DIR=/path/to/public node test/e2e/test_full_gameplay_e2e.mjs

import { spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = path.resolve(__dirname, '../..');
const C_BIN = process.env.C_BIN || path.join(REPO_ROOT, 'build/stronghold_server');
const DATA_DIR = process.env.SP_DATA_DIR || '';
const PUBLIC_DIR = process.env.SP_PUBLIC_DIR || '';
const REPO_DIR = process.env.SP_REPO_DIR || (DATA_DIR ? path.dirname(DATA_DIR) : '');
const PORT = Number(process.env.E2E_PORT || 19411);

if (!DATA_DIR || !fs.existsSync(path.join(DATA_DIR, 'stages.json'))) {
  console.error('ERROR: Set SP_DATA_DIR to a valid GameData directory containing stages.json');
  process.exit(2);
}

const stagesJson = JSON.parse(fs.readFileSync(path.join(DATA_DIR, 'stages.json'), 'utf8'));

function getDeployTiles(stageId, isBoss = false) {
  const stg = stagesJson[stageId];
  const out = [];
  if (!stg) return [[10, 4], [10, 5], [9, 4], [11, 4], [10, 3], [11, 5]];
  const r0 = isBoss ? 0 : 9, r1 = isBoss ? 5 : 12;
  const c0 = 0, c1 = isBoss ? 20 : 10;
  const grid = stg.tiles || stg.rows;
  if (Array.isArray(grid)) {
    for (let r = r0; r <= r1 && r < grid.length; r++) {
      const row = grid[r];
      for (let c = c0; c <= c1 && c < row.length; c++) {
        const ch = typeof row === 'string' ? row[c] : (row[c]?.buildable ?? row[c]?.type ?? '');
        if (ch === '.' || ch === 'R' || ch === 'M' || ch === 'G' || ch === 'H' || ch === 'MELEE' || ch === 'RANGED' || ch === 'ALL' || ch === 1 || ch === 2 || ch === 3) {
          out.push([r, c]);
        }
      }
    }
  }
  if (Array.isArray(stg.deployTiles)) {
    for (const dt of stg.deployTiles) {
      const r = Array.isArray(dt) ? dt[0] : dt.row;
      const c = Array.isArray(dt) ? dt[1] : dt.col;
      if (r >= r0 && r <= r1 && c >= c0 && c <= c1) out.push([r, c]);
    }
  }
  if (out.length === 0) {
    for (let r = r0; r <= r1; r++) for (let c = c0 + 1; c <= c1 - 1; c++) out.push([r, c]);
  }
  return out;
}

const args = ['--port', String(PORT), '--host', '127.0.0.1', '--data', DATA_DIR, '--threads', '4'];
if (PUBLIC_DIR && fs.existsSync(PUBLIC_DIR)) args.push('--public', PUBLIC_DIR);
if (REPO_DIR && fs.existsSync(REPO_DIR)) args.push('--repo', REPO_DIR);

const srv = spawn(C_BIN, args, { cwd: REPO_ROOT, stdio: ['ignore', 'pipe', 'pipe'] });
let srvErr = '';
srv.stderr.on('data', d => srvErr += d.toString());

async function waitHealth(ms = 15000) {
  const t0 = Date.now();
  while (Date.now() - t0 < ms) {
    try {
      const r = await fetch(`http://127.0.0.1:${PORT}/healthz`);
      if (r.ok) return await r.json();
    } catch {}
    await new Promise(r => setTimeout(r, 100));
  }
  throw new Error('Server healthz timeout: ' + srvErr);
}

function connectWs() {
  return new Promise((resolve, reject) => {
    const ws = new WebSocket(`ws://127.0.0.1:${PORT}/ws`);
    const msgs = [];
    ws.addEventListener('message', ev => {
      try { msgs.push(JSON.parse(String(ev.data))); } catch {}
    });
    ws.addEventListener('open', () => resolve({
      ws, msgs,
      send(o) { ws.send(JSON.stringify(o)); },
      async waitFor(pred, ms = 10000) {
        const t0 = Date.now();
        while (Date.now() - t0 < ms) {
          for (let i = msgs.length - 1; i >= 0; i--) if (pred(msgs[i])) return msgs[i];
          await new Promise(r => setTimeout(r, 20));
        }
        return null;
      },
      latest(t) { return msgs.filter(m => m.t === t).at(-1); },
      errs() { return msgs.filter(m => m.t === 'error' || m.t === 'err'); },
      clear() { msgs.length = 0; }
    }));
    ws.addEventListener('error', reject);
  });
}

let passed = 0;
const failures = [];
function check(cond, msg) {
  if (!cond) {
    failures.push(msg);
    console.error(`  [FAIL] ${msg}`);
  } else {
    passed++;
    console.log(`  [PASS] ${msg}`);
  }
}

async function deployPiece(client, uid, stageId, ridBase) {
  const tiles = getDeployTiles(stageId, false);
  const b0 = client.latest('m.private')?.board?.length || 0;
  for (let i = 0; i < Math.min(tiles.length, 28); i++) {
    const [r, c] = tiles[i];
    client.send({ t: 'g.move', uid, to: { area: 'board', row: r, col: c }, dir: 'RIGHT', rid: ridBase + i });
    await new Promise(x => setTimeout(x, 35));
    const bNow = client.latest('m.private')?.board?.length || 0;
    if (bNow > b0) return { row: r, col: c };
  }
  return null;
}

try {
  const hz = await waitHealth();

  console.log('\n=== SUITE 1: HTTP, SECURITY, MIME, WELCOME & ERROR WIRE FORMAT ===');
  check(hz.ok === true && hz.engine === 'stronghold-engine-c' && hz.dataLoaded === true, `healthz ok engine=${hz.engine} stages=${hz.stages} chess=${hz.chess}`);

  const r404 = await fetch(`http://127.0.0.1:${PORT}/fonts/nonexistent.css`);
  check(r404.status === 404 && !(r404.headers.get('content-type') || '').includes('json'), `404 CSS MIME=${r404.headers.get('content-type')}`);

  const rPlug = await fetch(`http://127.0.0.1:${PORT}/plugins/index.json`);
  const plugJson = await rPlug.json();
  check(rPlug.status === 200 && typeof plugJson.vanilla === 'string' && plugJson.vanilla.length === 64, `/plugins/index.json valid vanilla hash`);

  const c1 = await connectWs();
  c1.send({ t: 'hello', name: 'Suite1User', rid: 1 });
  const w1 = await c1.waitFor(m => m.t === 'welcome');
  check(Array.isArray(w1?.diyKitted) && w1.diyKitted.length >= 134, `welcome.diyKitted len=${w1?.diyKitted?.length}`);
  check(typeof w1?.content?.vanilla === 'string' && Array.isArray(w1?.versions) && w1.versions.length >= 1, `welcome.content & welcome.versions present`);
  check(Array.isArray(w1?.queueRules) && w1.queueRules.includes('standard'), `welcome.queueRules present`);

  c1.clear();
  c1.send({ t: 'room.start', rid: 2 });
  const e1 = await c1.waitFor(m => m.t === 'error' || m.t === 'err');
  check(e1?.t === 'error' && e1?.code === 'NOT_IN_ROOM', `error wire t=${e1?.t} code=${e1?.code}`);

  console.log('\n=== SUITE 2: ROOM LIFECYCLE & ALL room.* CONTROLS ===');
  c1.clear();
  c1.send({ t: 'room.create', mode: 'solo', difficulty: 'FUNNY', rid: 3 });
  const rs1 = await c1.waitFor(m => m.t === 'room.state');
  check(rs1?.mode === 'solo' && rs1?.difficulty === 'FUNNY' && rs1?.modeId === 'mode_single_funny' && !('version' in rs1),
    `room.create solo FUNNY (vanilla version omitted)`);

  c1.clear();
  c1.send({ t: 'room.setDifficulty', difficulty: 'HARD', rid: 4 });
  const rs2 = await c1.waitFor(m => m.t === 'room.state');
  check(rs2?.difficulty === 'HARD' && rs2?.modeId === 'mode_single_hard', `room.setDifficulty -> HARD`);

  c1.clear();
  c1.send({ t: 'room.setSoloUnlimited', on: true, rid: 5 });
  const rs3 = await c1.waitFor(m => m.t === 'room.state');
  check(rs3?.soloUnlimited === true, `room.setSoloUnlimited -> true`);

  c1.clear();
  c1.send({ t: 'room.setMode', mode: 'coop', rid: 6 });
  const rs4 = await c1.waitFor(m => m.t === 'room.state');
  check(rs4?.mode === 'coop' && rs4?.modeId === 'mode_multi_hard', `room.setMode -> coop`);

  c1.clear();
  c1.send({ t: 'room.setAiPicksLast', on: true, rid: 7 });
  const rs5 = await c1.waitFor(m => m.t === 'room.state');
  check(rs5?.aiPicksLast === true, `room.setAiPicksLast -> true`);

  c1.clear();
  c1.send({ t: 'room.addBot', rid: 8 });
  await c1.waitFor(m => m.t === 'room.state');
  c1.clear();
  c1.send({ t: 'room.setBotBand', seat: 1, bandId: 'band_chen', rid: 9 });
  const rs6 = await c1.waitFor(m => m.t === 'room.state');
  check(rs6?.seats?.[1]?.band === 'band_chen', `room.setBotBand seat 1 -> band_chen`);

  // Second human joins & gets kicked, third joins as spectator & gets removed
  const c2 = await connectWs();
  c2.send({ t: 'hello', name: 'KickMe', rid: 1 });
  const w2 = await c2.waitFor(m => m.t === 'welcome');
  c2.send({ t: 'room.join', code: rs6.code, rid: 2 });
  const rsWithC2 = await c2.waitFor(m => m.t === 'room.state');
  const kickSeat = rsWithC2?.seats?.findIndex(s => s && s.playerId === w2.playerId);
  c1.clear(); c2.clear();
  c1.send({ t: 'room.kick', seat: kickSeat, playerId: w2.playerId, rid: 10 });
  const kicked = await c2.waitFor(m => m.t === 'room.closed', 3000);
  check(!!kicked, `room.kick evicted player with room.closed`);
  c2.ws.close();

  const cSpec = await connectWs();
  cSpec.send({ t: 'hello', name: 'SpecUser', rid: 1 });
  const ws3 = await cSpec.waitFor(m => m.t === 'welcome');
  cSpec.send({ t: 'room.spectate', code: rs6.code, rid: 2 });
  const rsSpec = await cSpec.waitFor(m => m.t === 'room.state');
  check(rsSpec?.spectators?.some(s => s.playerId === ws3.playerId), `spectator joined room`);
  cSpec.clear();
  c1.send({ t: 'room.removeSpectator', playerId: ws3.playerId, rid: 11 });
  const remSpec = await cSpec.waitFor(m => m.t === 'room.closed', 3000);
  check(!!remSpec, `room.removeSpectator evicted spectator`);
  cSpec.ws.close();

  c1.send({ t: 'room.leave', rid: 12 });
  await new Promise(r => setTimeout(r, 150));
  c1.ws.close();

  console.log('\n=== SUITE 3: ECONOMY, SHOP, DEPLOY/RECALL, EQUIP/UNEQUIP, DESTROY, PAUSE, UNITSTATS ===');
  const e = await connectWs();
  e.send({ t: 'hello', name: 'EconTester', rid: 1 });
  const wE = await e.waitFor(m => m.t === 'welcome');
  e.send({ t: 'room.create', mode: 'solo', difficulty: 'FUNNY', rid: 2 });
  await e.waitFor(m => m.t === 'room.state');
  e.send({ t: 'room.start', rid: 3 });
  const eInfo = await e.waitFor(m => m.t === 'm.public' && m.phase === 'INFO_CHECK');
  check(eInfo?.lastRound === 9 && eInfo?.stageId === 'act1autochess_m01' && eInfo?.factions?.length === 3 && eInfo?.disabledBonds?.length > 0 && eInfo?.bannedChess?.length > 0,
    `FUNNY INFO_CHECK 9 rounds, m01, 3 factions, disabledBonds=${eInfo?.disabledBonds?.length}, bannedChess=${eInfo?.bannedChess?.length}`);

  e.send({ t: 'g.infoReady', rid: 4 });
  await e.waitFor(m => m.t === 'm.public' && m.phase === 'BAND_DRAFT');
  e.send({ t: 'g.band', bandId: 'band_amiya', rid: 5 });
  await e.waitFor(m => m.t === 'm.public' && m.phase === 'PREP', 8000);
  await e.waitFor(m => m.t === 'm.private' && m.shop?.slots?.length === 4, 4000);

  // Test freeze & unfreeze
  e.clear();
  e.send({ t: 'g.freeze', rid: 10 });
  const pF1 = await e.waitFor(m => m.t === 'm.private' && m.shop?.frozen === true);
  check(pF1?.shop?.frozen === true, `g.freeze locked shop`);
  e.clear();
  e.send({ t: 'g.freeze', rid: 11 });
  const pF2 = await e.waitFor(m => m.t === 'm.private' && m.shop?.frozen === false);
  check(pF2?.shop?.frozen === false, `g.freeze unlocked shop`);

  // Buy chess -> deploy -> recall to hand -> deploy again -> buy item -> equip -> unequip -> sell
  const pCur = e.latest('m.private');
  const cs0 = pCur.shop.slots.findIndex(s => s && s.kind === 'chess');
  e.clear();
  e.send({ t: 'g.buy', slot: cs0, rid: 12 });
  const pBuy = await e.waitFor(m => m.t === 'm.private' && m.hand?.some(Boolean));
  const unit = pBuy.hand.find(Boolean);
  check(!!unit && pBuy.funds === pCur.funds - pCur.shop.slots[cs0].price, `g.buy deducted exact funds (${pCur.funds} -> ${pBuy.funds})`);

  const pos = await deployPiece(e, unit.uid, eInfo.stageId, 20);
  check(!!pos, `g.move({area:'board'}) deployed uid=${unit.uid} at (${pos?.row},${pos?.col})`);

  // Recall back to hand
  e.clear();
  e.send({ t: 'g.move', uid: unit.uid, to: { area: 'hand', idx: 0 }, rid: 60 });
  const pRec = await e.waitFor(m => m.t === 'm.private' && m.board?.length === 0);
  check(pRec?.board?.length === 0 && pRec?.hand?.some(h => h && h.uid === unit.uid), `g.move({area:'hand'}) recalled unit to hand`);

  // Redeploy to board
  const pos2 = await deployPiece(e, unit.uid, eInfo.stageId, 70);
  check(!!pos2, `redeployed unit back to board`);

  // Test g.unitStats, g.pause, g.peek, g.autoplay, state.resync
  e.clear();
  e.send({ t: 'g.unitStats', seq: 1, rid: 110 });
  e.send({ t: 'g.pause', on: true, rid: 111 });
  e.send({ t: 'g.pause', on: false, rid: 112 });
  e.send({ t: 'g.peek', open: true, rid: 113 });
  e.send({ t: 'g.peek', open: false, rid: 114 });
  e.send({ t: 'state.resync', rid: 115 });
  await new Promise(r => setTimeout(r, 250));
  check(e.errs().length === 0, `g.unitStats/pause/peek/state.resync all succeeded with 0 errors`);

  // Test g.sell
  const fBeforeSell = e.latest('m.private').funds;
  e.clear();
  e.send({ t: 'g.sell', uid: unit.uid, rid: 120 });
  const pSold = await e.waitFor(m => m.t === 'm.private' && m.board?.length === 0);
  check(pSold?.board?.length === 0 && pSold?.funds > fBeforeSell, `g.sell removed unit & refunded gold (${fBeforeSell} -> ${pSold?.funds})`);

  console.log('\n=== SUITE 4: FULL 9-ROUND FUNNY SOLO PLAYTHROUGH -> BOSS / RESULT -> REPLAY ===');
  e.send({ t: 'g.setSpeed', speed: 4, rid: 130 });
  let maxRoundReached = 1;
  let sawDamagePositive = false;
  let sawBossField = false;
  let resultMsg = null;

  for (let guard = 0; guard < 18; guard++) {
    const pub = e.latest('m.public');
    const priv = e.latest('m.private');
    if (pub?.round > maxRoundReached) maxRoundReached = pub.round;
    if (pub?.phase === 'RESULT' || e.latest('m.result')) {
      resultMsg = e.latest('m.result') || pub;
      break;
    }
    if (pub?.phase === 'PREP') {
      // Upgrade shop if we can afford & have board units
      let cur = e.latest('m.private');
      if (cur && cur.board.length >= 2 && cur.shop?.upgradePrice > 0 && cur.funds >= cur.shop.upgradePrice && cur.shop.level < 4) {
        e.send({ t: 'g.levelUp', rid: 200 + guard * 20 });
        await new Promise(r => setTimeout(r, 80));
      }
      // Buy and deploy as many chess pieces as possible!
      for (let k = 0; k < 4; k++) {
        cur = e.latest('m.private');
        if (!cur) break;
        const sl = (cur.shop?.slots || []).findIndex(s => s && s.kind === 'chess' && !s.sold && s.price <= cur.funds);
        if (sl < 0) break;
        e.send({ t: 'g.buy', slot: sl, rid: 210 + guard * 20 + k });
        await new Promise(r => setTimeout(r, 80));
        // Claim any rewardOffer if 3-of-a-kind merged!
        if (e.latest('m.private')?.rewardOffer) {
          e.send({ t: 'g.reward', idx: 0, rid: 215 + guard * 20 + k });
          await new Promise(r => setTimeout(r, 80));
        }
        const h = e.latest('m.private')?.hand?.find(x => x && x.kind === 'chess');
        if (h) await deployPiece(e, h.uid, eInfo.stageId, 220 + guard * 40 + k * 30);
      }
      // Ready for combat
      e.clear();
      e.send({ t: 'g.ready', ready: true, rid: 900 + guard });
      const nextP = await e.waitFor(m => m.t === 'm.public' && ['PREP', 'SP_DRAFT', 'RESULT'].includes(m.phase), 40000);
      const dmgs = e.msgs.filter(m => m.t === 'm.damage');
      if (dmgs.some(d => d.owners?.some(o => o.playerId === wE.playerId && o.total > 0))) sawDamagePositive = true;
      const flds = e.msgs.filter(m => m.t === 'm.field');
      if (flds.some(f => f.kind === 'boss')) sawBossField = true;
      if (e.latest('m.result')) { resultMsg = e.latest('m.result'); break; }
      if (!nextP) break;
    } else if (pub?.phase === 'SP_DRAFT') {
      e.clear();
      e.send({ t: 'g.choice', idx: 0, rid: 950 + guard });
      await e.waitFor(m => m.t === 'm.public' && m.phase !== 'SP_DRAFT', 6000);
    } else {
      await new Promise(r => setTimeout(r, 250));
    }
  }
  console.log(`  Playthrough stats: maxRound=${maxRoundReached}, sawDamagePositive=${sawDamagePositive}, sawBossField=${sawBossField}, hasResult=${!!resultMsg}`);
  check(maxRoundReached >= 3, `played through multiple rounds (maxRound=${maxRoundReached})`);
  check(sawDamagePositive, `real operator combat produced positive m.damage for p1`);
  check(!!resultMsg, `match completed cleanly into RESULT (resultMsg received)`);

  // Verify room returns to lobby-ready state (inMatch=false) or can leave cleanly
  await new Promise(r => setTimeout(r, 400));
  e.ws.close();

  console.log('\n=== SUITE 5: 2-HUMAN COOP CONSENSUS 2x SPEED + g.watch + MID-MATCH RECONNECT ===');
  const p1 = await connectWs(), p2 = await connectWs();
  p1.send({ t: 'hello', name: 'CoopA', rid: 1 });
  p2.send({ t: 'hello', name: 'CoopB', rid: 1 });
  const [wp1, wp2] = await Promise.all([p1.waitFor(m => m.t === 'welcome'), p2.waitFor(m => m.t === 'welcome')]);

  p1.send({ t: 'room.create', mode: 'coop', difficulty: 'HARD', rid: 2 });
  const cr = await p1.waitFor(m => m.t === 'room.state');
  p2.send({ t: 'room.join', code: cr.code, rid: 2 });
  await p2.waitFor(m => m.t === 'room.state');
  p2.send({ t: 'room.ready', ready: true, rid: 3 });
  p1.send({ t: 'room.addBot', rid: 3 });
  p1.send({ t: 'room.addBot', rid: 4 });
  await new Promise(r => setTimeout(r, 200));

  p1.clear(); p2.clear();
  p1.send({ t: 'room.start', rid: 5 });
  const cpInfo = await p1.waitFor(m => m.t === 'm.public' && m.phase === 'INFO_CHECK');
  check(cpInfo?.lastRound === 14 && cpInfo?.hiddenRound === 15 && cpInfo?.players?.length === 4, `2-human HARD coop INFO_CHECK 14 rounds + hiddenRound=15`);

  p1.send({ t: 'g.infoReady', rid: 6 });
  p2.send({ t: 'g.infoReady', rid: 6 });
  await p1.waitFor(m => m.t === 'm.public' && m.phase === 'BAND_DRAFT');
  p1.send({ t: 'g.band', bandId: 'band_amiya', rid: 7 });
  p2.send({ t: 'g.band', bandId: 'band_chen', rid: 7 });
  await Promise.all([
    p1.waitFor(m => m.t === 'm.public' && m.phase === 'PREP', 10000),
    p2.waitFor(m => m.t === 'm.public' && m.phase === 'PREP', 10000)
  ]);

  // Consensus 2x speed test: 1/2 should NOT activate; 2/2 MUST activate!
  p1.clear();
  p1.send({ t: 'g.speedVote', agree: true, rid: 8 });
  const sv1 = await p1.waitFor(m => m.t === 'm.public' && m.speedVote?.agreed?.length === 1);
  check(sv1?.speedVote?.agreed?.length === 1 && sv1?.speedVote?.need === 2 && sv1?.speedVote?.on === false,
    `2-human speedVote 1/2 -> on=false (consensus required)`);

  p1.clear();
  p2.send({ t: 'g.speedVote', agree: true, rid: 8 });
  const sv2 = await p1.waitFor(m => m.t === 'm.public' && m.speedVote?.agreed?.length === 2);
  check(sv2?.speedVote?.agreed?.length === 2 && sv2?.speedVote?.next === true && sv2?.speedVote?.on === false,
    `2-human speedVote 2/2 in PREP -> next=true, on=false (deferred until battle start)`);

  // Mid-COMBAT disconnect & reconnect for p2!
  p1.clear(); p2.clear();
  p1.send({ t: 'g.ready', ready: true, rid: 9 });
  p2.send({ t: 'g.ready', ready: true, rid: 9 });
  const [f1, f2, cpub] = await Promise.all([
    p1.waitFor(m => m.t === 'm.field', 6000),
    p2.waitFor(m => m.t === 'm.field', 6000),
    p1.waitFor(m => m.t === 'm.public' && m.phase === 'COMBAT', 6000)
  ]);
  check(cpub?.speedVote?.on === true && cpub?.speedVote?.speed === 4,
    `2-human speedVote applied on COMBAT start -> on=true speed=4`);
  check(!!f1 && !!f2 && f1.fieldId !== f2.fieldId, `2-human COMBAT started with distinct fields`);

  p2.ws.close();
  await new Promise(r => setTimeout(r, 300));
  const p2Re = await connectWs();
  p2Re.send({ t: 'hello', name: 'CoopB', token: wp2.token, rid: 20 });
  const wRe = await p2Re.waitFor(m => m.t === 'welcome');
  const pubRe = await p2Re.waitFor(m => m.t === 'm.public' && m.phase === 'COMBAT', 4000);
  const fldRe = await p2Re.waitFor(m => m.t === 'm.field', 4000);
  check(wRe?.resumed === true && wRe?.playerId === wp2.playerId && pubRe?.phase === 'COMBAT' && !!fldRe,
    `mid-COMBAT reconnect resumed=true playerId=${wRe?.playerId} restored COMBAT + m.field`);

  p1.ws.close(); p2Re.ws.close();

  console.log('\n=== SUITE 6: MATCHMAKING QUEUE E2E ===');
  const q1 = await connectWs();
  q1.send({ t: 'hello', name: 'QueuePlayer', rid: 1 });
  await q1.waitFor(m => m.t === 'welcome');
  q1.clear();
  q1.send({ t: 'queue.join', mode: 'coop', difficulty: 'NORMAL', rid: 2 });
  const qOk = await q1.waitFor(m => m.t === 'ok' || m.t === 'queue.state', 3000);
  check(!!qOk && q1.errs().length === 0, `queue.join accepted cleanly`);
  q1.clear();
  q1.send({ t: 'queue.cancel', rid: 3 });
  const qCan = await q1.waitFor(m => m.t === 'ok' || m.t === 'queue.state', 3000);
  check(!!qCan && q1.errs().length === 0, `queue.cancel succeeded cleanly`);
  q1.ws.close();

  console.log(`\n========================================`);
  console.log(`FULL E2E SUMMARY: ${passed} passed, ${failures.length} failed`);
  console.log(`========================================`);
  if (failures.length > 0) process.exitCode = 1;
} finally {
  srv.kill('SIGTERM');
}
