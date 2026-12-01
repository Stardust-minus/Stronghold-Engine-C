#!/usr/bin/env node
// Real Headless Google Chrome End-to-End Interactive UI Test Suite
// Verifies actual browser rendering, clicks, double-click buy, room switching,
// combat streaming, F5 reload reconnect, and 2-tab human coop against stronghold_server.
//
// Usage:
//   SP_DATA_DIR=/path/to/data SP_PUBLIC_DIR=/path/to/public PUPPETEER_PKG=/path/to/package.json \
//     node test/e2e/test_chrome_ui_e2e.mjs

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
const PORT = Number(process.env.CHROME_E2E_PORT || 19421);

if (!DATA_DIR || !PUBLIC_DIR || !fs.existsSync(CHROME_PATH)) {
  console.error('ERROR: Set SP_DATA_DIR, SP_PUBLIC_DIR and ensure CHROME_PATH exists');
  process.exit(2);
}

const require = createRequire(process.env.PUPPETEER_PKG || path.join(REPO_DIR, 'package.json'));
const puppeteer = require('puppeteer-core');

const srv = spawn(C_BIN, [
  '--port', String(PORT), '--host', '127.0.0.1',
  '--repo', REPO_DIR, '--data', DATA_DIR, '--public', PUBLIC_DIR, '--threads', '4'
], { cwd: REPO_ROOT, stdio: ['ignore', 'pipe', 'pipe'] });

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
    window.__enemySpawns = [];
    const Orig = window.WebSocket;
    window.WebSocket = function(url, proto) {
      const ws = proto ? new Orig(url, proto) : new Orig(url);
      ws.addEventListener('message', (e) => {
        try {
          const o = JSON.parse(e.data);
          window.__wsCounts[o.t] = (window.__wsCounts[o.t] || 0) + 1;
          if (o.t === 'welcome') window.__lastWelcome = o;
          if (o.t === 'room.state') window.__lastRoom = o;
          if (o.t === 'm.public') window.__lastPub = o;
          if (o.t === 'm.private') window.__lastPriv = o;
          if (o.t === 'error' || o.t === 'err') window.__wsErrs.push(o);
          if (o.t === 'b.ev' && Array.isArray(o.ev)) {
            for (const ev of o.ev) {
              if (ev[0] === 'spawn' && ev[1]?.side === 'enemy') window.__enemySpawns.push(ev[1]);
            }
          }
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

async function clickText(page, regex, wait = 650, last = false) {
  const res = await page.evaluate((reSrc, pickLast) => {
    const re = new RegExp(reSrc);
    const hits = [...document.querySelectorAll('button, [role="button"]')]
      .filter(el => el.offsetParent !== null && !el.disabled && re.test(el.textContent.trim().replace(/\s+/g, ' ')));
    const el = pickLast ? hits.at(-1) : hits[0];
    if (el) { el.click(); return el.textContent.trim().replace(/\s+/g, ' ').slice(0, 45); }
    return null;
  }, regex.source, last);
  await new Promise(r => setTimeout(r, wait));
  return res;
}

let browser;
try {
  await waitHealth();
  browser = await puppeteer.launch({
    executablePath: CHROME_PATH,
    headless: true,
    args: ['--no-sandbox', '--disable-setuid-sandbox', '--disable-gpu-sandbox', '--use-gl=angle', '--use-angle=swiftshader']
  });

  console.log('\n=== CHROME E2E 1: FULL SOLO FLOW + SHOP BUY + 2X SPEED + COMBAT + F5 RECONNECT ===');
  const { page, ce, pe } = await setupPage(browser);
  await page.goto(`http://127.0.0.1:${PORT}/`, { waitUntil: 'networkidle2', timeout: 25000 });
  await new Promise(r => setTimeout(r, 900));

  const w = await page.evaluate(() => window.__lastWelcome);
  check(w && Array.isArray(w.diyKitted) && w.diyKitted.length >= 134, `Chrome received welcome with diyKitted=${w?.diyKitted?.length}`);

  await clickText(page, /关闭公告/, 300);
  await clickText(page, /SOLO独立模拟/, 400);
  await clickText(page, /开始模拟/, 700);

  // Switch difficulty in Room UI: 标准模拟 -> 险境模拟 -> 确认
  await clickText(page, /标准模拟/, 400);
  await clickText(page, /险境模拟/, 400);
  await clickText(page, /确认/, 700, true);
  const roomState = await page.evaluate(() => window.__lastRoom);
  check(roomState?.difficulty === 'NORMAL' && !('version' in roomState), `Chrome switched room to NORMAL (vanilla version omitted)`);

  // Start match -> verify INFO_CHECK real factions & 14 rounds
  await clickText(page, /开始模拟/, 1100);
  const infoState = await page.evaluate(() => ({ pub: window.__lastPub, txt: document.body.innerText }));
  check(infoState.pub?.phase === 'INFO_CHECK' && infoState.pub?.lastRound === 14 && infoState.pub?.factions?.length === 3,
    `Chrome INFO_CHECK 14 rounds + 3 factions=${JSON.stringify(infoState.pub?.factions)}`);
  check(!infoState.txt.includes('本局没有特训敌人'), `Chrome INFO_CHECK UI shows real factions`);

  // Band draft -> pick Amiya -> confirm -> wait cleanly for PREP Round 1
  await clickText(page, /准备就绪/, 800);
  await clickText(page, /阿米娅/, 400);
  await clickText(page, /确认选择/, 500);
  let inPrep = false;
  for (let i = 0; i < 16; i++) {
    await new Promise(r => setTimeout(r, 400));
    const st = await page.evaluate(() => ({ pub: window.__lastPub, hasRefresh: document.body.innerText.includes('刷新') }));
    if (st.pub?.phase === 'PREP' && st.pub?.round === 1 && st.hasRefresh) { inPrep = true; break; }
  }
  check(inPrep, `Chrome entered PREP Round 1`);

  // Double-click shop chess card to buy into hand!
  const fundsBefore = await page.evaluate(() => window.__lastPriv?.funds ?? 0);
  const boughtText = await page.evaluate(() => {
    const card = [...document.querySelectorAll('button.scard, .scard')]
      .find(b => b.offsetParent !== null && !b.disabled);
    if (!card) return null;
    card.click();
    setTimeout(() => card.click(), 100);
    return card.textContent.trim().replace(/\s+/g, ' ').slice(0, 35);
  });
  await new Promise(r => setTimeout(r, 700));
  const afterBuy = await page.evaluate(() => ({
    funds: window.__lastPriv?.funds ?? 0,
    handCount: (window.__lastPriv?.hand || []).filter(Boolean).length
  }));
  check(!!boughtText && afterBuy.handCount >= 1 && afterBuy.funds < fundsBefore,
    `Chrome double-click shop buy (${boughtText}): hand=${afterBuy.handCount}, funds ${fundsBefore}->${afterBuy.funds}`);

  // Refresh, Freeze, 2x Speed
  await clickText(page, /刷新/, 450);
  await clickText(page, /冻结/, 450);
  await clickText(page, /2 倍速/, 450);
  const spdOk = await page.evaluate(() => window.__lastPub?.speedVote?.next === true && window.__lastPub?.speedVote?.on === false);
  check(spdOk, `Chrome 2x speed vote queued for next battle (next=true, on=false)`);

  // Ready -> COMBAT -> verify enemy_* spawns, m.field rect, m.damage, settle into Round 2 PREP!
  await clickText(page, /准备就绪/, 500);
  await clickText(page, /^准备就绪$/, 800, true);
  let reachedR2 = false;
  for (let i = 0; i < 45; i++) {
    await new Promise(r => setTimeout(r, 1000));
    const pub = await page.evaluate(() => window.__lastPub);
    if (pub?.phase === 'PREP' && pub?.round >= 2) { reachedR2 = true; break; }
  }
  const combatSummary = await page.evaluate(() => ({
    counts: window.__wsCounts,
    enemy0: window.__enemySpawns[0] || null,
    wsErrs: window.__wsErrs
  }));
  check(combatSummary.counts['m.field'] >= 1 && combatSummary.counts['b.snap'] >= 10 && combatSummary.counts['m.damage'] >= 1,
    `Chrome combat stream ok: m.field=${combatSummary.counts['m.field']} b.snap=${combatSummary.counts['b.snap']} m.damage=${combatSummary.counts['m.damage']}`);
  check(combatSummary.enemy0 && String(combatSummary.enemy0.defId).startsWith('enemy_'),
    `Chrome spawned real enemy: defId=${combatSummary.enemy0?.defId} name=${combatSummary.enemy0?.name}`);
  check(reachedR2, `Chrome settled Round 1 cleanly into Round 2 PREP`);

  // F5 page reload mid-match -> verify seamless session resume!
  await page.reload({ waitUntil: 'networkidle2', timeout: 20000 });
  await new Promise(r => setTimeout(r, 1500));
  const afterReload = await page.evaluate(() => ({
    welcome: window.__lastWelcome,
    pub: window.__lastPub
  }));
  check(afterReload.welcome?.resumed === true && afterReload.pub?.phase === 'PREP' && afterReload.pub?.round >= 2,
    `Chrome F5 reload resumed=true back into Round ${afterReload.pub?.round} ${afterReload.pub?.phase}`);

  check(pe.length === 0, `Chrome solo ZERO uncaught pageerrors (got ${pe.length})`);
  check(ce.filter(s => !s.includes('404')).length === 0, `Chrome solo ZERO MIME/403/JS console errors`);
  check(combatSummary.wsErrs.length === 0, `Chrome solo ZERO unexpected WS errors`);
  await page.close();

  console.log('\n=== CHROME E2E 2: TWO-TAB HUMAN COOP JOIN BY ROOM CODE ===');
  const ctx1 = await browser.createBrowserContext();
  const ctx2 = await browser.createBrowserContext();
  const tab1 = await setupPage(browser, ctx1);
  const tab2 = await setupPage(browser, ctx2);
  await Promise.all([
    tab1.page.goto(`http://127.0.0.1:${PORT}/`, { waitUntil: 'networkidle2', timeout: 25000 }),
    tab2.page.goto(`http://127.0.0.1:${PORT}/`, { waitUntil: 'networkidle2', timeout: 25000 })
  ]);
  await new Promise(r => setTimeout(r, 800));
  await clickText(tab1.page, /关闭公告/, 250);
  await clickText(tab2.page, /关闭公告/, 250);

  // Tab 1 creates ALLIANCE coop room
  await clickText(tab1.page, /ALLIANCE同盟模拟/, 400);
  await clickText(tab1.page, /开始模拟|创建/, 800);
  const room1 = await tab1.page.evaluate(() => window.__lastRoom);
  check(room1 && room1.mode === 'coop' && room1.code?.length === 4, `Tab1 created coop room code=${room1?.code}`);

  // Tab 2 joins by room code
  await clickText(tab2.page, /密钥加入/, 400);
  const entered = await tab2.page.evaluate((code) => {
    const inp = [...document.querySelectorAll('input')].find(i => i.offsetParent !== null);
    if (!inp) return false;
    const setter = Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, 'value').set;
    setter.call(inp, code);
    inp.dispatchEvent(new Event('input', { bubbles: true }));
    return true;
  }, room1?.code || '');
  await new Promise(r => setTimeout(r, 250));
  await clickText(tab2.page, /加入|进入|确认/, 900, true);
  const room2 = await tab2.page.evaluate(() => window.__lastRoom);
  check(entered && room2?.code === room1?.code && room2?.seats?.filter(Boolean).length === 2,
    `Tab2 joined coop room ${room2?.code} (seats=${room2?.seats?.filter(Boolean).length})`);
  check(tab1.pe.length === 0 && tab2.pe.length === 0, `Two-tab coop ZERO uncaught pageerrors`);

  await tab1.page.close();
  await tab2.page.close();

  console.log(`\n========================================`);
  console.log(`CHROME UI E2E SUMMARY: ${passed} passed, ${failures.length} failed`);
  console.log(`========================================`);
  if (failures.length > 0) process.exitCode = 1;
} finally {
  if (browser) await browser.close();
  srv.kill('SIGTERM');
}
