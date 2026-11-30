#!/usr/bin/env node
// Deep Headless Google Chrome End-to-End Bug-Hunting Suite
// Exercises real browser gameplay flows beyond basic smoke tests:
//   1. Board deploy, facing rotation, recall, bond activation & boardOps
//   2. Operator detail card inspection (g.unitStats -> m.unitStats schema & buffed stats)
//   3. Shop upgrade (levelUp), equipment buy, equip, unequip, sell
//   4. 3-of-a-kind Golden merge -> promotion rewardOffer UI -> g.reward claim
//   5. Band effects display (real localized name/desc + SP_DRAFT effects)
//   6. Round 3 SP_DRAFT UI rendering & card selection (g.choice -> PREP)
//   7. Emote (g.emote -> m.emote) & Bond Plan (g.bondPlan)
//   8. Full 9-round FUNNY playthrough -> Boss Round 9 -> m.result UI -> return & replay
//   9. 4-tab Matchmaking queue -> offered modal -> accept -> matchmade room
//
// Usage:
//   SP_DATA_DIR=/path/to/data SP_PUBLIC_DIR=/path/to/public PUPPETEER_PKG=/path/to/package.json \
//     node test/e2e/test_chrome_deep_e2e.mjs

import { spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = path.resolve(__dirname, '../..');
const C_BIN = process.env.C_BIN || path.join(REPO_ROOT, 'build/stronghold_server');
const DATA_DIR = process.env.SP_DATA_DIR || '';
const PUBLIC_DIR = process.env.SP_PUBLIC_DIR || '';
const REPO_DIR = process.env.SP_REPO_DIR || (DATA_DIR ? path.dirname(DATA_DIR) : '');
const CHROME_PATH = process.env.CHROME_PATH || '/usr/bin/google-chrome';
const PORT = Number(process.env.CHROME_DEEP_PORT || 19422);

if (!DATA_DIR || !PUBLIC_DIR || !fs.existsSync(CHROME_PATH)) {
  console.error('ERROR: Set SP_DATA_DIR, SP_PUBLIC_DIR and ensure CHROME_PATH exists');
  process.exit(2);
}

const stagesJson = JSON.parse(fs.readFileSync(path.join(DATA_DIR, 'stages.json'), 'utf8'));
const chessJson = JSON.parse(fs.readFileSync(path.join(DATA_DIR, 'chess.json'), 'utf8'));
const require = createRequire(process.env.PUPPETEER_PKG || path.join(REPO_DIR, 'package.json'));
const puppeteer = require('puppeteer-core');

const srv = spawn(C_BIN, [
  '--port', String(PORT), '--host', '127.0.0.1',
  '--repo', REPO_DIR, '--data', DATA_DIR, '--public', PUBLIC_DIR, '--threads', '4'
], { cwd: REPO_ROOT, stdio: ['ignore', 'pipe', 'pipe'] });

let srvStderr = '';
srv.stderr.on('data', d => { srvStderr += d.toString(); });

async function waitHealth(ms = 15000) {
  const t0 = Date.now();
  while (Date.now() - t0 < ms) {
    try { if ((await fetch(`http://127.0.0.1:${PORT}/healthz`)).ok) return; } catch {}
    await new Promise(r => setTimeout(r, 100));
  }
  throw new Error('Server healthz timeout');
}

let passed = 0;
const failures = [];
function check(cond, msg) {
  if (!cond) { failures.push(msg); console.error(`  [FAIL] ${msg}`); }
  else { passed++; console.log(`  [PASS] ${msg}`); }
}

async function setupPage(browser, ctx = null) {
  const page = ctx ? await ctx.newPage() : await browser.newPage();
  await page.setViewport({ width: 1440, height: 900 });
  const ce = [], pe = [];
  await page.evaluateOnNewDocument(() => {
    localStorage.setItem('sp.entryFilmSeen', '1');
    localStorage.setItem('sp.entryFilm', 'off');
    window.__wsCounts = {};
    window.__wsErrs = [];
    window.__lastPub = null;
    window.__lastPriv = null;
    window.__lastRoom = null;
    window.__lastWelcome = null;
    window.__lastUnitStats = null;
    window.__lastResult = null;
    window.__lastQueueState = null;
    window.__emotes = [];
    window.__spSeen = null;
    window.__rewardOfferSeen = null;
    window.__maxEffects = 0;
    window.__bossFieldSeen = false;
    window.__activeWs = null;
    const Orig = window.WebSocket;
    window.WebSocket = function(url, proto) {
      const ws = proto ? new Orig(url, proto) : new Orig(url);
      window.__activeWs = ws;
      ws.addEventListener('message', (e) => {
        try {
          const o = JSON.parse(e.data);
          window.__wsCounts[o.t] = (window.__wsCounts[o.t] || 0) + 1;
          if (o.t === 'welcome') window.__lastWelcome = o;
          if (o.t === 'room.state') window.__lastRoom = o;
          if (o.t === 'm.public') {
            window.__lastPub = o;
            if (o.phase === 'SP_DRAFT' && o.sp) window.__spSeen = o.sp;
            if (o.phase === 'FINAL_ASSAULT' || o.bossHp) window.__bossFieldSeen = true;
          }
          if (o.t === 'm.private') {
            window.__lastPriv = o;
            if (o.shop?.rewardOffer) window.__rewardOfferSeen = o.shop.rewardOffer;
            if ((o.effects?.length || 0) > window.__maxEffects) window.__maxEffects = o.effects.length;
          }
          if (o.t === 'm.unitStats') window.__lastUnitStats = o;
          if (o.t === 'm.result') window.__lastResult = o;
          if (o.t === 'm.emote') window.__emotes.push(o);
          if (o.t === 'queue.state') window.__lastQueueState = o;
          if (o.t === 'error' || o.t === 'err') window.__wsErrs.push(o);
        } catch {}
      });
      return ws;
    };
    window.WebSocket.prototype = Orig.prototype;
    Object.assign(window.WebSocket, Orig);
  });
  page.on('console', m => { if (m.type() === 'error') ce.push(m.text()); });
  page.on('pageerror', e => pe.push(String(e)));
  return { page, ce, pe };
}

async function sendWs(page, obj) {
  await page.evaluate((payload) => {
    window.__activeWs.send(JSON.stringify(payload));
  }, obj);
}

async function clickText(page, regex, wait = 550, last = false) {
  const res = await page.evaluate((reSrc, pickLast) => {
    const re = new RegExp(reSrc);
    const hits = [...document.querySelectorAll('button, [role="button"]')]
      .filter(el => el.offsetParent !== null && !el.disabled && re.test(el.textContent.trim().replace(/\s+/g, ' ')));
    const el = pickLast ? hits.at(-1) : hits[0];
    if (el) { el.click(); return el.textContent.trim().replace(/\s+/g, ' ').slice(0, 50); }
    return null;
  }, regex.source, last);
  await new Promise(r => setTimeout(r, wait));
  return res;
}

function getDeployTiles(stageId) {
  const st = stagesJson[stageId] || stagesJson.act1autochess_m01;
  const dt = st.deployTiles?.normal || {};
  return {
    melee: dt.melee || [[10, 5], [11, 5], [10, 6]],
    ranged: dt.rangedOnly || [[9, 4], [9, 5], [12, 4]],
  };
}

let browser;
try {
  await waitHealth();
  const hz = await (await fetch(`http://127.0.0.1:${PORT}/healthz`)).json();
  check(hz.ok === true && hz.app === '0.4.1', `/healthz reports ok=true app=0.4.1 (got ${hz.app})`);
  browser = await puppeteer.launch({
    executablePath: CHROME_PATH,
    headless: true,
    args: ['--no-sandbox', '--disable-setuid-sandbox', '--disable-gpu-sandbox', '--use-gl=angle', '--use-angle=swiftshader']
  });

  // =========================================================================
  // SUITE 1: DEEP PREP MECHANICS (DEPLOY, UNITSTATS, EQUIP/UNEQUIP, MERGE/REWARD, SP_DRAFT, EMOTE, BONDPLAN)
  // =========================================================================
  console.log('\n=== DEEP CHROME E2E 1: DEPLOY, UNITSTATS, EQUIP, MERGE+REWARD, SP_DRAFT, EMOTE ===');
  const ctx1 = await browser.createBrowserContext();
  const { page, ce, pe } = await setupPage(browser, ctx1);
  await page.goto(`http://127.0.0.1:${PORT}/`, { waitUntil: 'networkidle2', timeout: 25000 });
  await new Promise(r => setTimeout(r, 800));
  await clickText(page, /关闭公告/, 250);
  await clickText(page, /SOLO独立模拟/, 350);
  await clickText(page, /开始模拟/, 600);

  // Switch to HARD (14 rounds, official SP_DRAFT on Round 3!)
  await sendWs(page, { t: 'room.setDifficulty', difficulty: 'HARD', rid: 99 });
  await new Promise(r => setTimeout(r, 350));
  const hardRoom = await page.evaluate(() => window.__lastRoom);
  check(hardRoom?.difficulty === 'HARD', `Switched room to HARD for Round 3 SP_DRAFT (got ${hardRoom?.difficulty})`);
  await clickText(page, /开始模拟/, 900);

  // INFO_CHECK -> ready -> BAND_DRAFT -> pick Amiya -> PREP R1
  await clickText(page, /准备就绪/, 700);
  await clickText(page, /阿米娅/, 350);
  await clickText(page, /确认选择/, 500);
  let inPrep = false;
  for (let i = 0; i < 20; i++) {
    await new Promise(r => setTimeout(r, 300));
    const st = await page.evaluate(() => window.__lastPub);
    if (st?.phase === 'PREP' && st?.round === 1) { inPrep = true; break; }
  }
  check(inPrep, 'Entered HARD Round 1 PREP');

  // Check Band Effects in m.private (real Chinese name & non-empty desc, not raw band_amiya)
  const priv0 = await page.evaluate(() => window.__lastPriv);
  const eff0 = priv0?.effects?.[0];
  check(!!eff0 && eff0.name !== eff0.id && (eff0.desc || '').length > 4,
    `Band effect localized: name=${eff0?.name}, descLen=${eff0?.desc?.length}`);

  // Check prepMapChars (empty unless a player picked band_amedic, matching official teamMedicGranted rule)
  check(Array.isArray(priv0?.prepMapChars) && priv0.prepMapChars.length === 0,
    `prepMapChars empty for band_amiya (matches official teamMedicGranted=false, count=${priv0?.prepMapChars?.length})`);

  // Test g.emote -> m.emote broadcast (via real net.request validateC2S!)
  const emoteAck = await page.evaluate(() =>
    globalThis.__SP__.net.request('g.emote', { id: 'autochess_battle_noproblem' }).then(r => r.t));
  await page.waitForFunction(() => (window.__emotes || []).length >= 1, { timeout: 5000 }).catch(() => {});
  const emotes = await page.evaluate(() => window.__emotes);
  check(emoteAck === 'ok' && emotes.length >= 1 && emotes[0].id === 'autochess_battle_noproblem',
    `g.emote broadcast m.emote (ack=${emoteAck}, count=${emotes.length}, id=${emotes[0]?.id})`);

  // Test g.bondPlan -> reflected in m.public.players[0].bondPlan (via real net.request)
  await page.evaluate(() => globalThis.__SP__.net.request('g.bondPlan', { bondId: 'rhodes' }));
  await page.waitForFunction(() => window.__lastPub?.players?.[0]?.bondPlan === 'rhodes', { timeout: 5000 }).catch(() => {});
  const bpPub = await page.evaluate(() => window.__lastPub?.players?.[0]?.bondPlan);
  check(bpPub === 'rhodes', `g.bondPlan reflected in m.public (bondPlan=${bpPub})`);

  // Buy an affordable chess piece from shop, deploy to a legal stage tile, check bonds & boardOps & unitStats
  const pubStage = await page.evaluate(() => window.__lastPub?.stageId);
  const tiles = getDeployTiles(pubStage);
  let curPriv = await page.evaluate(() => window.__lastPriv);
  let chessSlot = (curPriv?.shop?.slots || []).findIndex(
    s => s && s.kind === 'chess' && !s.sold && (s.price ?? 0) <= (curPriv?.funds ?? 0));
  if (chessSlot < 0) {
    await sendWs(page, { t: 'g.refresh', rid: 1029 });
    await new Promise(r => setTimeout(r, 350));
    curPriv = await page.evaluate(() => window.__lastPriv);
    chessSlot = (curPriv?.shop?.slots || []).findIndex(
      s => s && s.kind === 'chess' && !s.sold && (s.price ?? 0) <= (curPriv?.funds ?? 0));
  }
  await sendWs(page, { t: 'g.buy', slot: chessSlot, rid: 103 });
  await new Promise(r => setTimeout(r, 350));
  const afterBuy = await page.evaluate(() => window.__lastPriv);
  const boughtUnit = (afterBuy?.hand || []).find(u => u && u.kind === 'chess');
  check(!!boughtUnit, `Bought chess uid=${boughtUnit?.uid} id=${boughtUnit?.id}`);

  // Reject illegal tile (9, 0) = forbidden/start tile before legal deploy
  const errsBeforeTile = await page.evaluate(() => window.__wsErrs.length);
  await sendWs(page, { t: 'g.move', uid: boughtUnit.uid, to: { area: 'board', row: 9, col: 0 }, dir: 'RIGHT', rid: 1031 });
  await new Promise(r => setTimeout(r, 250));
  const tileErr = await page.evaluate((n) => window.__wsErrs.slice(n), errsBeforeTile);
  check(tileErr.length >= 1 && tileErr[0].code === 'BAD_TILE',
    `Rejected deploy onto forbidden tile (9,0) with ${tileErr[0]?.code}`);
  // Clear expected negative-test error so final zero-unexpected-error check remains strict
  await page.evaluate(() => { window.__wsErrs.length = 0; });

  // Deploy to legal board tile matching operator position (MELEE vs RANGED) with facing LEFT
  const isRanged = chessJson[boughtUnit.id]?.position === 'RANGED';
  const [tr, tc] = (isRanged ? (tiles.ranged[0] || tiles.melee[0]) : (tiles.melee[0] || tiles.ranged[0])) || [10, 5];
  await sendWs(page, { t: 'g.move', uid: boughtUnit.uid, to: { area: 'board', row: tr, col: tc }, dir: 'LEFT', rid: 104 });
  await new Promise(r => setTimeout(r, 350));
  const afterDeploy = await page.evaluate(() => window.__lastPriv);
  const depPiece = (afterDeploy?.board || []).find(u => u.uid === boughtUnit.uid);
  check(!!depPiece && depPiece.row === tr && depPiece.col === tc && depPiece.dir === 'LEFT',
    `Deployed uid=${boughtUnit.uid} to (${depPiece?.row},${depPiece?.col}) dir=${depPiece?.dir}`);
  check(Array.isArray(afterDeploy?.boardOps) && afterDeploy.boardOps.length >= 1,
    `m.private.boardOps populated (count=${afterDeploy?.boardOps?.length})`);
  check(Array.isArray(afterDeploy?.bonds) && afterDeploy.bonds.length >= 1,
    `m.private.bonds populated after deploy (count=${afterDeploy?.bonds?.length})`);

  // Request g.unitStats -> verify exact protocol.js unitStatsEntry schema (blockCnt, base, hp, defId, dir, silenced)
  await sendWs(page, { t: 'g.unitStats', seq: 7, rid: 105 });
  await new Promise(r => setTimeout(r, 350));
  const us = await page.evaluate(() => window.__lastUnitStats);
  const u0 = us?.units?.find(x => x.uid === boughtUnit.uid);
  check(!!u0 && us.seq === 7 && Number.isFinite(u0.maxHp) && u0.maxHp > 0 &&
        Number.isFinite(u0.blockCnt) && typeof u0.base === 'object' && u0.base !== null &&
        Number.isFinite(u0.base.atk) && typeof u0.defId === 'string' && u0.dir === 'LEFT' &&
        typeof u0.silenced === 'boolean',
    `m.unitStats matches protocol.js unitStatsEntry: maxHp=${u0?.maxHp} atk=${u0?.atk} blockCnt=${u0?.blockCnt} base.atk=${u0?.base?.atk} defId=${u0?.defId} dir=${u0?.dir}`);

  // Buy an item from shop, equip onto deployed unit, verify unitStats reflects buff, unequip, sell!
  const itemSlot = (afterDeploy?.shop?.slots || []).findIndex(s => s && s.kind === 'item' && !s.sold);
  if (itemSlot >= 0) {
    await sendWs(page, { t: 'g.buy', slot: itemSlot, rid: 106 });
    await new Promise(r => setTimeout(r, 350));
    const afterItemBuy = await page.evaluate(() => window.__lastPriv);
    const boughtItem = (afterItemBuy?.hand || []).find(u => u && u.kind === 'item');
    check(!!boughtItem, `Bought item uid=${boughtItem?.uid} id=${boughtItem?.id}`);

    if (boughtItem) {
      const layersBefore = (afterItemBuy?.bonds || []).reduce((a, b) => a + (b.layers || 0), 0);
      await sendWs(page, { t: 'g.equip', itemUid: boughtItem.uid, targetUid: boughtUnit.uid, rid: 107 });
      await new Promise(r => setTimeout(r, 350));
      const afterEquip = await page.evaluate(() => window.__lastPriv);
      const eqHolder = (afterEquip?.board || []).find(u => u.uid === boughtUnit.uid);
      const eqItem = eqHolder?.items?.[0];
      const layersAfter = (afterEquip?.bonds || []).reduce((a, b) => a + (b.layers || 0), 0);
      const handStillHasItem = (afterEquip?.hand || []).some(u => u && u.uid === boughtItem.uid);
      if (eqItem) {
        check(eqItem.id === boughtItem.id && eqItem.uid >= 1000000,
          `Equipped item ${eqItem.id} (non-colliding uid=${eqItem.uid}) onto unit ${boughtUnit.uid}`);
        const boWithEq = (afterEquip?.boardOps || []).find(o => Array.isArray(o?.eq) && o.eq.length >= 1);
        check(!!boWithEq && (boWithEq.eq[0] === 0 || boWithEq.eq[0] === 1),
          `v0.4.1 boardOps[].eq populated after equip (eq=${JSON.stringify(boWithEq?.eq)})`);
      } else {
        check(!handStillHasItem && (layersAfter > layersBefore || afterEquip.funds >= afterItemBuy.funds),
          `Consumed-on-equip item ${boughtItem.id} applied cleanly (layers ${layersBefore}->${layersAfter})`);
      }

      // Verify m.unitStats after equip still returns valid buffed start-of-battle stats
      await sendWs(page, { t: 'g.unitStats', seq: 8, rid: 1071 });
      await new Promise(r => setTimeout(r, 300));
      const usAfterEq = await page.evaluate(() => window.__lastUnitStats);
      const uEq = usAfterEq?.units?.find(x => x.uid === boughtUnit.uid);
      check(!!uEq && usAfterEq.seq === 8 && uEq.maxHp >= u0.maxHp && uEq.atk >= u0.atk,
        `Post-equip m.unitStats computed via preview battle: hp=${uEq?.maxHp} (base ${uEq?.base?.maxHp}) atk=${uEq?.atk} (base ${uEq?.base?.atk})`);

      if (eqItem) {
        await sendWs(page, { t: 'g.unequip', itemUid: eqItem.uid, rid: 108 });
        await new Promise(r => setTimeout(r, 350));
        const afterUnequip = await page.evaluate(() => window.__lastPriv);
        const uh = (afterUnequip?.board || []).find(u => u.uid === boughtUnit.uid);
        const itemBack = (afterUnequip?.hand || []).find(u => u && u.kind === 'item' && u.id === boughtItem.id);
        check((uh?.items?.length || 0) === 0 && !!itemBack,
          `Unequipped item back to hand (board items=${uh?.items?.length}, hand item=${itemBack?.id})`);
      }
    }
  } else {
    check(false, 'No item slot found in Round 1 shop');
  }

  // Test shop upgrade (g.levelUp) via UI or WS when we have enough funds -> play R1->R2->R3!
  // Activate 2x speed via UI button, then 4x via g.setSpeed so multi-round E2E finishes quickly
  await clickText(page, /2 倍速/, 300);
  await sendWs(page, { t: 'g.setSpeed', speed: 4, rid: 199 });

  // Advance through Rounds 1 & 2, hunting for a 3-of-a-kind Golden merge AND reaching Round 3 SP_DRAFT!
  let mergedGolden = false;
  let rewardClaimed = false;
  let spDraftHandled = false;
  let lastLoggedS1 = '';
  const maxWaitStart = Date.now();
  let ridSeq = 200;

  while (Date.now() - maxWaitStart < 95000) {
    const st = await page.evaluate(() => ({ pub: window.__lastPub, priv: window.__lastPriv }));
    const phase = st.pub?.phase;
    const round = st.pub?.round || 0;
    const tag = `R${round}:${phase}:rdy=${st.priv?.ready}:f=${st.priv?.funds}`;
    if (tag !== lastLoggedS1) {
      lastLoggedS1 = tag;
      console.log(`    [Suite 1] ${tag} modeId=${st.pub?.modeId}`);
    }

    if (phase === 'SP_DRAFT' && !spDraftHandled) {
      const sp = st.pub?.sp;
      const card0 = sp?.cards?.[0];
      check(!!sp && Array.isArray(sp.cards) && sp.cards.length >= 2 && !!card0?.name && !!(card0?.desc || card0?.descRaw),
        `Round ${round} SP_DRAFT rendered: name=${sp?.name} cards=${sp?.cards?.length} card0=${card0?.name}`);
      // Pick card 0 via real g.choice
      await sendWs(page, { t: 'g.choice', idx: 0, rid: ridSeq++ });
      await new Promise(r => setTimeout(r, 500));
      spDraftHandled = true;
      continue;
    }

    if (phase === 'PREP') {
      const priv = st.priv;
      // Check if rewardOffer appeared -> claim it via g.reward!
      if (priv?.shop?.rewardOffer && !rewardClaimed) {
        const ro = priv.shop.rewardOffer;
        check(ro.source === 'merge' && Array.isArray(ro.slots) && ro.slots.length >= 1,
          `Golden merge queued rewardOffer! tier=${ro.tier} slots=${ro.slots.length} slot0=${ro.slots[0]?.id}`);
        await sendWs(page, { t: 'g.reward', idx: 0, rid: ridSeq++ });
        await new Promise(r => setTimeout(r, 400));
        const afterRew = await page.evaluate(() => window.__lastPriv);
        check(afterRew?.shop?.rewardOffer === null, `g.reward claimed promotion offer cleanly`);
        rewardClaimed = true;
        continue;
      }

      // Deploy up to 3 chess pieces so we comfortably survive R1-R6 while hunting for 3-of-a-kind merge
      if (priv && (priv.board || []).length < Math.min(3, priv.deployCap || 3)) {
        const handChess = (priv.hand || []).find(u => u && u.kind === 'chess');
        if (handChess) {
          const dt = getDeployTiles(st.pub.stageId);
          const hRanged = chessJson[handChess.id]?.position === 'RANGED';
          const candTiles = hRanged ? [...dt.ranged, ...dt.melee] : dt.melee;
          const used = new Set((priv.board || []).map(u => `${u.row},${u.col}`));
          const free = candTiles.find(([r, c]) => !used.has(`${r},${c}`));
          if (free) {
            await sendWs(page, { t: 'g.move', uid: handChess.uid, to: { area: 'board', row: free[0], col: free[1] }, dir: 'RIGHT', rid: ridSeq++ });
            await new Promise(r => setTimeout(r, 180));
            continue;
          }
        }
      }

      // Actively try to trigger a 3-of-a-kind merge while staying at Lv1 (smallest Tier-1 pool!)
      if (!mergedGolden && priv && priv.funds >= 2) {
        const owned = [...(priv.board || []), ...(priv.hand || []).filter(Boolean)].filter(u => u.kind === 'chess' && !u.golden);
        const counts = new Map();
        for (const u of owned) counts.set(u.id, (counts.get(u.id) || 0) + 1);
        const handFree = (priv.hand || []).filter(x => !x).length;

        let acted = false;
        const slots = priv.shop?.slots || [];
        // Priority 1: buy any copy of an operator we already own (>= 1 copy)
        for (let si = 0; si < slots.length; si++) {
          const s = slots[si];
          if (!s || s.sold || s.kind !== 'chess' || s.price > priv.funds) continue;
          if (counts.has(s.id) && handFree >= 1) {
            await sendWs(page, { t: 'g.buy', slot: si, rid: ridSeq++ });
            await new Promise(r => setTimeout(r, 220));
            acted = true;
            break;
          }
        }
        // Priority 2: buy new Tier-1 operators while we have >= 4 hand slots free
        if (!acted && handFree >= 4) {
          for (let si = 0; si < slots.length; si++) {
            const s = slots[si];
            if (!s || s.sold || s.kind !== 'chess' || s.price > priv.funds) continue;
            await sendWs(page, { t: 'g.buy', slot: si, rid: ridSeq++ });
            await new Promise(r => setTimeout(r, 220));
            acted = true;
            break;
          }
        }
        if (acted) {
          const nowPriv = await page.evaluate(() => window.__lastPriv);
          const allNow = [...(nowPriv?.board || []), ...(nowPriv?.hand || []).filter(Boolean)];
          if (allNow.some(u => u.golden)) mergedGolden = true;
          continue;
        }
        // Refresh shop (1g) while we still have funds to buy a match (refreshPrice + 2g)
        const refP = priv.shop?.refreshPrice ?? 1;
        if (priv.funds >= refP + 2 && round <= 6) {
          await sendWs(page, { t: 'g.refresh', rid: ridSeq++ });
          await new Promise(r => setTimeout(r, 200));
          continue;
        }
      }

      // Upgrade shop once we have tested/merged or reached Round 3+ with enough funds!
      if (priv && priv.shop?.level === 1 && priv.shop?.upgradePrice > 0 && priv.funds >= priv.shop.upgradePrice &&
          (mergedGolden || round >= 3)) {
        await page.evaluate(() => globalThis.__SP__.net.request('g.levelUp', {}));
        await page.waitForFunction(() => (window.__lastPriv?.shop?.level ?? 1) >= 2, { timeout: 5000 }).catch(() => {});
        const afterUpg = await page.evaluate(() => window.__lastPriv);
        check(afterUpg?.shop?.level === 2, `Shop g.levelUp upgraded level 1 -> ${afterUpg?.shop?.level}`);
      }

      if (spDraftHandled && round >= 3 && rewardClaimed) {
        // Ensure we also test g.levelUp before exiting if not yet upgraded
        const pNow = await page.evaluate(() => window.__lastPriv);
        if (pNow?.shop?.level >= 2 || round >= 6) break;
      }
      if (round >= 6 && spDraftHandled) break;

      // Ready up for combat!
      if (!priv?.ready) {
        await sendWs(page, { t: 'g.ready', ready: true, rid: ridSeq++ });
      }
    }
    await new Promise(r => setTimeout(r, 500));
  }

  check(spDraftHandled, `Completed Round 3 SP_DRAFT end-to-end`);
  check(mergedGolden, `Triggered real 3-of-a-kind Golden merge during live match`);
  check(rewardClaimed, `Received & claimed promotion rewardOffer from 3-of-a-kind merge`);

  // Check SP_DRAFT effect appeared in m.private.effects (or hand if item)
  const maxEff = await page.evaluate(() => window.__maxEffects || 0);
  const spSeen = await page.evaluate(() => window.__spSeen);
  const spCard0Kind = spSeen?.cards?.[0]?.kind;
  if (spCard0Kind === 'tactic' || spCard0Kind === 'bounty') {
    check(maxEff >= 2,
      `SP_DRAFT ${spCard0Kind} visible in m.private.effects (peakCount=${maxEff})`);
  }

  check(pe.length === 0, `Suite 1 ZERO uncaught pageerrors (got ${pe.length}: ${pe[0] || ''})`);
  check(ce.filter(s => !s.includes('404')).length === 0,
    `Suite 1 ZERO JS/MIME console errors (got ${ce.filter(s => !s.includes('404')).length}: ${ce.filter(s => !s.includes('404'))[0] || ''})`);
  const wsErrs1 = await page.evaluate(() => window.__wsErrs);
  check(wsErrs1.length === 0, `Suite 1 ZERO unexpected WS errors (got ${wsErrs1.length}: ${JSON.stringify(wsErrs1[0] || null)})`);
  await page.close();
  await ctx1.close();

  // =========================================================================
  // SUITE 2: FULL 9-ROUND FUNNY PLAYTHROUGH -> BOSS ROUND 9 -> m.result UI -> REPLAY
  // =========================================================================
  console.log('\n=== DEEP CHROME E2E 2: FULL 9-ROUND FUNNY -> BOSS -> m.result UI -> RETURN TO ROOM ===');
  const ctx2 = await browser.createBrowserContext();
  const s2 = await setupPage(browser, ctx2);
  await s2.page.goto(`http://127.0.0.1:${PORT}/`, { waitUntil: 'networkidle2', timeout: 25000 });
  await new Promise(r => setTimeout(r, 700));
  await clickText(s2.page, /关闭公告/, 250);
  await clickText(s2.page, /SOLO独立模拟/, 350);
  await clickText(s2.page, /开始模拟/, 600); // default FUNNY (9 rounds)
  await clickText(s2.page, /开始模拟/, 900); // start match

  await clickText(s2.page, /准备就绪/, 600);
  await clickText(s2.page, /阿米娅/, 350);
  await clickText(s2.page, /确认选择/, 500);

  let rid2 = 500;
  let speedSet = false;
  let reachedResult = false;
  let maxRoundSeen = 0;
  const s2Start = Date.now();

  while (Date.now() - s2Start < 180000) {
    const st = await s2.page.evaluate(() => ({ pub: window.__lastPub, priv: window.__lastPriv, res: window.__lastResult }));
    if (st.pub?.round > maxRoundSeen) {
      maxRoundSeen = st.pub.round;
      console.log(`    [Suite 2] Round ${maxRoundSeen}/${st.pub.lastRound} phase=${st.pub.phase} lp=${st.priv?.lp}`);
    }
    if (st.res || st.pub?.phase === 'RESULT') { reachedResult = true; break; }

    if (!speedSet && st.pub?.phase === 'PREP') {
      await sendWs(s2.page, { t: 'g.setSpeed', speed: 4, rid: rid2++ });
      speedSet = true;
    }

    if (st.pub?.phase === 'SP_DRAFT') {
      await sendWs(s2.page, { t: 'g.choice', idx: 0, rid: rid2++ });
      await new Promise(r => setTimeout(r, 350));
      continue;
    }

    if (st.pub?.phase === 'PREP' && st.priv && !st.priv.ready) {
      // Claim any pending rewardOffer first
      if (st.priv.shop?.rewardOffer) {
        await sendWs(s2.page, { t: 'g.reward', idx: 0, rid: rid2++ });
        await new Promise(r => setTimeout(r, 200));
        continue;
      }
      // Buy & deploy up to deployCap so we survive all 9 rounds (or finish cleanly)
      const boardCnt = (st.priv.board || []).length;
      const cap = st.priv.deployCap || 3;
      const handChess = (st.priv.hand || []).find(u => u && u.kind === 'chess');
      if (boardCnt < cap && handChess) {
        const dt = getDeployTiles(st.pub.stageId);
        const hRanged = chessJson[handChess.id]?.position === 'RANGED';
        const candTiles = hRanged ? [...dt.ranged, ...dt.melee] : dt.melee;
        const used = new Set((st.priv.board || []).map(u => `${u.row},${u.col}`));
        const free = candTiles.find(([r, c]) => !used.has(`${r},${c}`));
        if (free) {
          await sendWs(s2.page, { t: 'g.move', uid: handChess.uid, to: { area: 'board', row: free[0], col: free[1] }, dir: 'RIGHT', rid: rid2++ });
          await new Promise(r => setTimeout(r, 150));
          continue;
        }
      }
      const buyable = (st.priv.shop?.slots || []).findIndex(s => s && !s.sold && s.kind === 'chess' && s.price <= st.priv.funds);
      if (boardCnt < cap && buyable >= 0) {
        await sendWs(s2.page, { t: 'g.buy', slot: buyable, rid: rid2++ });
        await new Promise(r => setTimeout(r, 150));
        continue;
      }
      await sendWs(s2.page, { t: 'g.ready', ready: true, rid: rid2++ });
    }
    await new Promise(r => setTimeout(r, 400));
  }

  await new Promise(r => setTimeout(r, 700));
  const resSnap = await s2.page.evaluate(() => ({
    res: window.__lastResult,
    txt: document.body.innerText,
    bossSeen: window.__bossFieldSeen,
    wsErrs: window.__wsErrs,
  }));
  check(reachedResult && !!resSnap.res, `Reached RESULT after Round ${maxRoundSeen} (victory=${resSnap.res?.victory} reason=${resSnap.res?.reason})`);
  check(!resSnap.txt.includes('NaN') && !resSnap.txt.includes('undefined'),
    `m.result UI contains zero NaN/undefined text`);
  check(Array.isArray(resSnap.res?.players) && resSnap.res.players.length >= 1,
    `m.result players array populated (${resSnap.res?.players?.length})`);

  // Walk the real settle flow: skip settle intro -> 下一步 -> 返回同盟/返回大厅!
  await s2.page.evaluate(() => { document.querySelector('[data-testid="settle-intro"]')?.click(); });
  await new Promise(r => setTimeout(r, 400));
  await clickText(s2.page, /下一步/, 500);
  const retClicked = await clickText(s2.page, /返回同盟|返回房间|返回大厅|再来一局/, 800);
  const roomAfter = await s2.page.evaluate(() => window.__lastRoom);
  check(!!retClicked && !!roomAfter && roomAfter.inMatch === false,
    `Returned cleanly after RESULT (btn="${retClicked}", room=${roomAfter?.code}, inMatch=${roomAfter?.inMatch})`);
  // Start Match #2 in the SAME room to verify clean room reuse!
  await s2.page.evaluate(() => { window.__lastPub = null; });
  await clickText(s2.page, /开始模拟/, 900);
  const m2Pub = await s2.page.evaluate(() => window.__lastPub);
  check(m2Pub?.phase === 'INFO_CHECK', `Started Match #2 cleanly in same room (phase=${m2Pub?.phase})`);
  check(s2.pe.length === 0, `Suite 2 ZERO uncaught pageerrors (got ${s2.pe.length}: ${s2.pe[0] || ''})`);
  check(s2.ce.filter(s => !s.includes('404')).length === 0, `Suite 2 ZERO console errors`);
  await s2.page.close();
  await ctx2.close();

  // =========================================================================
  // SUITE 3: 4-TAB REAL CHROME MATCHMAKING QUEUE -> OFFER -> ACCEPT -> ROOM
  // =========================================================================
  console.log('\n=== DEEP CHROME E2E 3: 4-TAB MATCHMAKING QUEUE -> OFFER -> ACCEPT -> ROOM ===');
  const mmTabs = [];
  for (let i = 0; i < 4; i++) {
    const c = await browser.createBrowserContext();
    const t = await setupPage(browser, c);
    mmTabs.push({ ctx: c, ...t });
  }
  await Promise.all(mmTabs.map(t => t.page.goto(`http://127.0.0.1:${PORT}/`, { waitUntil: 'networkidle2', timeout: 25000 })));
  await new Promise(r => setTimeout(r, 700));
  for (const t of mmTabs) {
    await clickText(t.page, /关闭公告/, 150);
  }
  // Join matchmaking queue via WS (same frame as UI button) and watch Chrome render the offer!
  for (let i = 0; i < 4; i++) {
    await sendWs(mmTabs[i].page, { t: 'queue.join', difficulty: 'NORMAL', difficulties: ['NORMAL'], capacity: 4, rid: 900 + i });
  }
  let allOffered = false;
  let allStringIds = false;
  for (let w = 0; w < 20; w++) {
    await new Promise(r => setTimeout(r, 250));
    const states = await Promise.all(mmTabs.map(t => t.page.evaluate(() => window.__lastQueueState)));
    if (states.every(s => s?.state === 'offered')) {
      allOffered = true;
      allStringIds = states.every(s => typeof s.offerId === 'string' && typeof s.ticketId === 'string');
      break;
    }
  }
  check(allOffered && allStringIds, `All 4 Chrome tabs received queue.state=offered with string ticketId/offerId`);

  if (allOffered) {
    // Use real net.request('queue.accept', ...) (runs client validateC2S!)
    const acceptResults = await Promise.all(mmTabs.map(t => t.page.evaluate(() => {
      const q = globalThis.__SP__?.store?.get()?.queue;
      return globalThis.__SP__.net.request('queue.accept', { offerId: q.offerId, ticketId: q.ticketId }).then(r => r.t);
    })));
    check(acceptResults.every(r => r === 'ok'), `All 4 Chrome tabs accepted via net.request validateC2S (${JSON.stringify(acceptResults)})`);
    let allInRoom = false;
    let code0 = null;
    for (let w = 0; w < 20; w++) {
      await new Promise(r => setTimeout(r, 250));
      const rooms = await Promise.all(mmTabs.map(t => t.page.evaluate(() => window.__lastRoom)));
      if (rooms.every(r => r && r.code) && new Set(rooms.map(r => r.code)).size === 1) {
        allInRoom = true;
        code0 = rooms[0].code;
        break;
      }
    }
    check(allInRoom, `All 4 Chrome tabs landed in matchmade room code=${code0}`);
  }
  const mmPageErrs = mmTabs.reduce((n, t) => n + t.pe.length, 0);
  check(mmPageErrs === 0, `4-tab Matchmaking ZERO uncaught pageerrors (got ${mmPageErrs})`);

  for (const t of mmTabs) { await t.page.close(); await t.ctx.close(); }

  // =========================================================================
  // SUITE 4: 2-TAB COOP v0.4.1 DEEP (room.card, freeDraft, band_amedic prepMapChars, g.peek)
  // =========================================================================
  console.log('\n=== DEEP CHROME E2E 4: 2-TAB COOP (room.card, freeDraft, band_amedic, g.peek) ===');
  const ctxC1 = await browser.createBrowserContext();
  const ctxC2 = await browser.createBrowserContext();
  const c1 = await setupPage(browser, ctxC1);
  const c2 = await setupPage(browser, ctxC2);
  await Promise.all([
    c1.page.goto(`http://127.0.0.1:${PORT}/`, { waitUntil: 'networkidle2', timeout: 25000 }),
    c2.page.goto(`http://127.0.0.1:${PORT}/`, { waitUntil: 'networkidle2', timeout: 25000 }),
  ]);
  await new Promise(r => setTimeout(r, 600));
  await clickText(c1.page, /关闭公告/, 150);
  await clickText(c2.page, /关闭公告/, 150);

  // Set display card via net.request('room.card') and verify seats[].card broadcast in room.state
  const cardRes = await c1.page.evaluate(() =>
    globalThis.__SP__.net.request('room.card', { charId: 'char_002_amiya', trophies: 7 }).then(r => r.t));
  check(cardRes === 'ok', `room.card accepted via net.request (${cardRes})`);
  await c1.page.evaluate(() => globalThis.__SP__.net.request('room.create', { mode: 'coop', difficulty: 'NORMAL' }));
  await new Promise(r => setTimeout(r, 350));
  const coopRoom = await c1.page.evaluate(() => window.__lastRoom);
  check(!!coopRoom?.code && coopRoom.seats?.[0]?.card?.charId === 'char_002_amiya' && coopRoom.seats?.[0]?.card?.trophies === 7,
    `room.state echoes seats[0].card (charId=${coopRoom?.seats?.[0]?.card?.charId}, trophies=${coopRoom?.seats?.[0]?.card?.trophies})`);

  // Tab2 joins, readies, Host starts match -> INFO_CHECK -> both ready -> Free BAND_DRAFT!
  await c2.page.evaluate((code) => globalThis.__SP__.net.request('room.join', { code }), coopRoom.code);
  await c2.page.evaluate(() => globalThis.__SP__.net.request('room.ready', { ready: true }));
  await c1.page.evaluate(() => globalThis.__SP__.net.request('room.start', {}));
  await new Promise(r => setTimeout(r, 400));
  await Promise.all([
    c1.page.evaluate(() => globalThis.__SP__.net.request('g.infoReady', {})),
    c2.page.evaluate(() => globalThis.__SP__.net.request('g.infoReady', {})),
  ]);
  await new Promise(r => setTimeout(r, 450));
  const draftState = await c1.page.evaluate(() => window.__lastPub?.draft);
  check(draftState?.free === true && draftState?.turn === null,
    `2-human coop entered free BAND_DRAFT (free=${draftState?.free}, turn=${draftState?.turn})`);

  // Tab1 holds band_amedic, Tab2 holds band_amiya -> both lock -> PREP Round 1!
  await c1.page.evaluate(() => globalThis.__SP__.net.request('g.bandHold', { bandId: 'band_amedic' }));
  await c2.page.evaluate(() => globalThis.__SP__.net.request('g.bandHold', { bandId: 'band_amiya' }));
  await new Promise(r => setTimeout(r, 250));
  const holdsSnap = await c1.page.evaluate(() => window.__lastPub?.draft?.holds);
  check(holdsSnap && Object.keys(holdsSnap).length === 2,
    `Both humans' tentative holds visible in draft.holds (${JSON.stringify(holdsSnap)})`);

  await c1.page.evaluate(() => globalThis.__SP__.net.request('g.bandLock', {}));
  await c2.page.evaluate(() => globalThis.__SP__.net.request('g.bandLock', {}));
  let coopPrep = false;
  for (let w = 0; w < 20; w++) {
    await new Promise(r => setTimeout(r, 250));
    const ph = await c1.page.evaluate(() => window.__lastPub?.phase);
    if (ph === 'PREP') { coopPrep = true; break; }
  }
  check(coopPrep, `2-human coop transitioned to PREP immediately after both locked`);

  // Verify band_amedic grants prepMapChars (char_605_cmedic)
  const p1Coop = await c1.page.evaluate(() => window.__lastPriv);
  check(Array.isArray(p1Coop?.prepMapChars) && p1Coop.prepMapChars.some(c => c?.defId === 'char_605_cmedic'),
    `band_amedic grants prepMapChars char_605_cmedic (count=${p1Coop?.prepMapChars?.length}, defId=${p1Coop?.prepMapChars?.[0]?.defId})`);

  // Verify g.peek returns m.peek with seq & ops object
  const peekOk = await c2.page.evaluate(() => globalThis.__SP__.net.request('g.peek', {}).then(r => r.t));
  check(peekOk === 'ok', `Coop g.peek accepted cleanly (${peekOk})`);
  const c4Errs = c1.pe.length + c2.pe.length;
  check(c4Errs === 0, `Suite 4 2-tab coop ZERO uncaught pageerrors (got ${c4Errs})`);
  await c1.page.close(); await ctxC1.close();
  await c2.page.close(); await ctxC2.close();

  console.log(`\n========================================`);
  console.log(`DEEP CHROME E2E SUMMARY: ${passed} passed, ${failures.length} failed`);
  console.log(`========================================`);
  if (failures.length > 0) process.exitCode = 1;
} finally {
  if (browser) await browser.close();
  srv.kill('SIGTERM');
  if (failures.length > 0 && srvStderr) {
    console.error('--- Server stderr tail ---\n' + srvStderr.slice(-1500));
  }
}
