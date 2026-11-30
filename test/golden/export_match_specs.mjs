#!/usr/bin/env node
// test/golden/export_match_specs.mjs — One-time canonical full-match spec & golden checkpoint exporter
// for test_golden_matches_c.
//
// Reads all 21 official full-match scenarios and golden expectations from $SP_ROOT (Stronghold-Protocol)
// and writes a single self-contained JSON file ($GOLDEN_MATCH_SPECS_OUT or /tmp/sh_golden_match_specs.json)
// so the pure-C23 standalone runner (test/c/test_golden_matches_c.c) runs with ZERO Node.js at runtime.
//
// Usage:
//   SP_ROOT=/path/to/Stronghold-Protocol node test/golden/export_match_specs.mjs
//   SP_ROOT=/path/to/Stronghold-Protocol node test/golden/export_match_specs.mjs --out /tmp/sh_golden_match_specs.json

import { existsSync, mkdirSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const __dirname = dirname(fileURLToPath(import.meta.url));
const argv = process.argv.slice(2);

function argValue(flag, fallback = null) {
  const idx = argv.indexOf(flag);
  if (idx >= 0 && idx + 1 < argv.length) return argv[idx + 1];
  return fallback;
}

const SP_ROOT = resolve(
  argValue('--sp-root') ||
  process.env.SP_ROOT ||
  resolve(__dirname, '../../../Stronghold-Protocol'),
);

const DEFAULT_OUT = process.env.GOLDEN_MATCH_SPECS_OUT
  ? resolve(process.env.GOLDEN_MATCH_SPECS_OUT)
  : process.env.GOLDEN_SPECS_DIR
    ? resolve(process.env.GOLDEN_SPECS_DIR, 'sh_golden_match_specs.json')
    : '/tmp/sh_golden_match_specs.json';

const OUT_PATH = resolve(argValue('--out') || DEFAULT_OUT);

if (!existsSync(join(SP_ROOT, 'tools/golden.mjs'))) {
  console.error(`ERROR: Stronghold-Protocol not found at SP_ROOT=${SP_ROOT}`);
  console.error('Set SP_ROOT=/path/to/Stronghold-Protocol and re-run.');
  process.exit(2);
}

const spUrl = (rel) => pathToFileURL(resolve(SP_ROOT, rel)).href;

const [
  goldenMod,
  dataMod,
  gdMod,
  wavesMod,
  rngMod,
  secretMod,
  poolMod,
] = await Promise.all([
  import(spUrl('tools/golden.mjs')),
  import(spUrl('server/data.js')),
  import(spUrl('server/match/gamedata.js')),
  import(spUrl('server/match/waves.js')),
  import(spUrl('server/sim/rng.js')),
  import(spUrl('server/match/secret.js')),
  import(spUrl('server/match/pool.js')),
]);

const { scenariosOf, loadGolden, storedDigests } = goldenMod;
const { getData } = dataMod;
const { GameData } = gdMod;
const { setupMatchWaves, buildNormalWave, buildBossWave } = wavesMod;
const { createRng } = rngMod;
const { seedSecret, secretSeed } = secretMod;
const { drawDisabledBonds } = poolMod;

const QUIET = Object.freeze({ warn() {}, error() {}, info() {}, log() {}, debug() {} });
const liveData = getData({ log: QUIET });
const data = {
  ...liveData,
  config: {
    ...liveData.config,
    bossHpScale: { ...liveData.config.bossHpScale, perPlayer: true, coop: 1, solo: 1, aliveScaling: false },
    modes: Object.fromEntries(Object.entries(liveData.config.modes).map(([id, mode]) => [id, {
      ...mode,
      bossHpScale: {
        bloodPointKey: mode.bossHpScale?.bloodPointKey ?? null,
        unaffectedByEnemyScale: mode.bossHpScale?.unaffectedByEnemyScale ?? true,
      },
    }])),
  },
};

function finNum(v, fallback = 0) {
  return typeof v === 'number' && Number.isFinite(v) ? v : fallback;
}

function serializeRoute(r) {
  return {
    motion: r.motion ?? 'WALK',
    allowDiagonal: Boolean(r.allowDiagonal),
    start: Array.isArray(r.start) ? [r.start[0], r.start[1]] : null,
    end: Array.isArray(r.end) ? [r.end[0], r.end[1]] : null,
    checkpoints: Array.isArray(r.checkpoints) ? r.checkpoints : [],
    steps: Array.isArray(r.steps) ? r.steps : [],
  };
}

function serializeSpawn(s) {
  return {
    time: finNum(s.time, 0),
    enemyKey: s.enemyKey,
    routeIndex: finNum(s.routeIndex, 0),
    count: Math.max(1, Math.trunc(finNum(s.count, 1))),
    interval: Math.max(0, finNum(s.interval, 0)),
    tag: s.tag ?? null,
    countInTotal: typeof s.countInTotal === 'boolean' ? s.countInTotal : null,
    mods: {
      hpMul: finNum(s.mods?.hpMul, 1),
      atkMul: finNum(s.mods?.atkMul, 1),
      defMul: finNum(s.mods?.defMul, 1),
      resMul: finNum(s.mods?.resMul, 1),
      speedMul: finNum(s.mods?.speedMul, 1),
      aspdAdd: finNum(s.mods?.aspdAdd, 0),
      bountyCoins: finNum(s.mods?.bountyCoins, 0),
    },
  };
}

function serializeWave(round, kind, wave) {
  if (!wave) return null;
  const overrides = {};
  for (const [ek, ov] of Object.entries(wave.overrides || {})) {
    if (ov && ov.stats) overrides[ek] = ov.stats;
  }
  return {
    round,
    kind,
    templateId: wave.templateId ?? null,
    timeLimit: Number.isFinite(wave.timeLimit) ? wave.timeLimit : -1,
    routes: (wave.routes || []).map(serializeRoute),
    spawns: (wave.spawns || []).map(serializeSpawn),
    enemyOverrides: overrides,
  };
}

const matchList = scenariosOf('matches');
const stored = storedDigests(loadGolden('matches')) || {};
const exported = [];

for (const cfg of matchList) {
  const modeId = `mode_${cfg.mode === 'solo' ? 'single' : 'multi'}_${cfg.difficulty.toLowerCase()}`;
  const gd = new GameData(data, modeId);
  const secret = seedSecret(cfg.seed);

  // Reproduce exact official setup stream (same order as Match constructor: setupMatchWaves -> drawDisabledBonds)
  const rngSetup = createRng(secretSeed(secret, 'setup'));
  const waveSetup = setupMatchWaves(gd, rngSetup);
  const bans = drawDisabledBonds(gd, rngSetup);
  const rngWaves = createRng(secretSeed(secret, 'waves'));

  const bossRound = finNum(gd.bossRound, cfg.mode === 'solo' && cfg.difficulty === 'FUNNY' ? 9 : 14);
  const hiddenRound = gd.hiddenRound ? finNum(gd.hiddenRound, 0) : 0;
  const spRounds = gd.spRounds();
  const maxRound = hiddenRound > bossRound ? hiddenRound : bossRound;

  const seats = [];
  if (cfg.human) {
    seats.push({
      seat: 0,
      playerId: 'h_0',
      name: 'H-1',
      isBot: false,
      autoplay: true,
      connected: false,
      shopLevel: cfg.human.shopLevel ? finNum(cfg.human.shopLevel, 1) : 1,
      notOwned: Array.isArray(cfg.human.notOwned) ? [...cfg.human.notOwned] : [],
      diy: cfg.human.diy ? JSON.parse(JSON.stringify(cfg.human.diy)) : null,
    });
  }
  for (let i = 0; i < cfg.bots; i++) {
    seats.push({
      seat: seats.length,
      playerId: `ai_${i}`,
      name: `AI-${i + 1}`,
      isBot: true,
      autoplay: true,
      connected: true,
      shopLevel: 1,
      notOwned: [],
      diy: null,
    });
  }

  // Generate exact official per-round waves (normal rounds 1..bossRound-1, bossRound, optional hiddenRound)
  const waves = [];
  for (let r = 1; r < bossRound; r++) {
    const w = buildNormalWave(gd, rngWaves, waveSetup, r);
    waves.push(serializeWave(r, 'normal', w));
  }
  if (waveSetup.bossId) {
    const bwSolo = buildBossWave(gd, rngWaves, waveSetup, bossRound, {
      bossId: waveSetup.bossId,
      solo: true,
    });
    waves.push(serializeWave(bossRound, 'boss', bwSolo));
  }
  if (hiddenRound > bossRound && waveSetup.hiddenBossId) {
    const hwSolo = buildBossWave(gd, rngWaves, waveSetup, hiddenRound, {
      bossId: waveSetup.hiddenBossId,
      solo: true,
    });
    waves.push(serializeWave(hiddenRound, 'hidden', hwSolo));
  }

  const bossPoolPerPlayer = waveSetup.bossId ? finNum(gd.bossPoolHp(waveSetup.bossId, 1), 0) : 0;
  const hiddenPoolPerPlayer = waveSetup.hiddenBossId ? finNum(gd.bossPoolHp(waveSetup.hiddenBossId, 1), 0) : 0;
  const bossPoolInitial = waveSetup.bossId ? finNum(gd.bossPoolHp(waveSetup.bossId, seats.length), 0) : 0;
  const hiddenPoolInitial = waveSetup.hiddenBossId ? finNum(gd.bossPoolHp(waveSetup.hiddenBossId, seats.length), 0) : 0;

  const gold = stored[cfg.id] || null;
  const expectedPlayers = {};
  if (gold && gold.players) {
    for (const [pid, p] of Object.entries(gold.players)) {
      expectedPlayers[pid] = {
        alive: Boolean(p.alive),
        victory: Boolean(p.victory),
        roundsPassed: finNum(p.roundsPassed, 0),
        eliminatedRound: p.eliminatedRound == null ? -1 : finNum(p.eliminatedRound, -1),
        lp: finNum(p.lp, 0),
        bandId: p.bandId ?? null,
        reward: finNum(p.reward, 0),
        trophies: finNum(p.trophies, 0),
        stats: {
          activatedLayers: finNum(p.stats?.activatedLayers, 0),
          bossDamage: finNum(p.stats?.bossDamage, 0),
          dmgDealt: finNum(p.stats?.dmgDealt, 0),
          gold: finNum(p.stats?.gold, 0),
          itemsEquipped: finNum(p.stats?.itemsEquipped, 0),
          kills: finNum(p.stats?.kills, 0),
          leaks: finNum(p.stats?.leaks, 0),
          lpLost: finNum(p.stats?.lpLost, 0),
          merges: finNum(p.stats?.merges, 0),
          perfectRounds: finNum(p.stats?.perfectRounds, 0),
          refreshes: finNum(p.stats?.refreshes, 0),
        },
        lineupCount: Array.isArray(p.lineup) ? p.lineup.length : 0,
        bondCount: Array.isArray(p.bonds) ? p.bonds.length : 0,
        bonds: Array.isArray(p.bonds) ? p.bonds : [],
      };
    }
  }

  const expectedRounds = [];
  if (gold && Array.isArray(gold.rounds)) {
    for (const rr of gold.rounds) {
      const seatRows = {};
      for (const [k, v] of Object.entries(rr)) {
        if (k === 'round' || !Array.isArray(v)) continue;
        // ["alive","lp","prepFunds","funds","pending","level","deployed","board","layers","bonds","killed","total","leaks","gold"]
        seatRows[k] = {
          alive: finNum(v[0], 0),
          lp: finNum(v[1], 0),
          prepFunds: v[2] == null ? -1 : finNum(v[2], 0),
          funds: finNum(v[3], 0),
          pending: finNum(v[4], 0),
          level: finNum(v[5], 1),
          deployed: finNum(v[6], 0),
          boardHash: typeof v[7] === 'string' ? v[7] : '',
          layers: finNum(v[8], 0),
          bonds: typeof v[9] === 'string' ? v[9] : '',
          killed: v[10] == null ? -1 : finNum(v[10], 0),
          total: v[11] == null ? -1 : finNum(v[11], 0),
          leaks: v[12] == null ? -1 : finNum(v[12], 0),
          gold: finNum(v[13], 0),
        };
      }
      expectedRounds.push({ round: finNum(rr.round, 0), seats: seatRows });
    }
  }

  // Verify setup matches stored golden setup
  if (gold && gold.setup) {
    if (gold.setup.stageId !== waveSetup.stageId || gold.setup.bossId !== waveSetup.bossId) {
      console.warn(
        `WARN [${cfg.id}]: setup mismatch vs golden (${waveSetup.stageId}/${waveSetup.bossId} vs ${gold.setup.stageId}/${gold.setup.bossId})`,
      );
    }
  }

  exported.push({
    id: cfg.id,
    about: cfg.about || cfg.id,
    fast: Boolean(cfg.fast),
    mode: cfg.mode,
    modeId,
    difficulty: cfg.difficulty,
    seed: cfg.seed >>> 0,
    combat: cfg.clientCombat === false ? 'server' : 'client',
    boost: cfg.boost ? { lp: finNum(cfg.boost.lp, 0), layers: finNum(cfg.boost.layers, 0) } : null,
    rules: {
      bossRound,
      hiddenRound,
      maxRound,
      spRounds,
      lpCapPerRound: finNum(data.config.lpCapPerRound, 10),
      hiddenCoreSingle: finNum(data.config.hiddenCore?.single, 350),
      hiddenCoreMulti: finNum(data.config.hiddenCore?.multi, 1200),
      bossOvertimeAfter: finNum(data.config.bossOvertimeAfter, 150),
      bossOvertimeDrainPerSec: finNum(data.config.bossOvertimeDrainPerSec, 1),
      upgradePrices: gd.upgradePrices(),
      bossPoolPerPlayer,
      hiddenPoolPerPlayer,
      bossPoolInitial,
      hiddenPoolInitial,
    },
    setup: {
      stageId: waveSetup.stageId,
      bossId: waveSetup.bossId,
      hiddenBossId: waveSetup.hiddenBossId ?? null,
      factions: [...(waveSetup.factions || [])],
      disabledBonds: [...(bans.drawn || [])],
      staticOffBonds: [...(bans.staticOff || [])],
      bannedChess: [...(bans.banned || [])],
    },
    seats,
    waves,
    expected: gold
      ? {
          setup: gold.setup || null,
          end: {
            victory: Boolean(gold.end?.victory),
            roundsPassed: finNum(gold.end?.roundsPassed, 0),
            hiddenReached: Boolean(gold.end?.hiddenReached),
            hiddenCleared: Boolean(gold.end?.hiddenCleared),
            reason: gold.end?.reason ?? '',
            teamLp: gold.end?.teamLp == null ? -1 : finNum(gold.end.teamLp, -1),
            bossPoolLeft: gold.end?.bossPoolLeft == null ? -1 : finNum(gold.end.bossPoolLeft, -1),
            virtualMs: finNum(gold.end?.virtualMs, 0),
          },
          rounds: expectedRounds,
          players: expectedPlayers,
          hasStandIns: Boolean(gold.standIns),
          standInRoundsWithFielded: gold.standIns
            ? (gold.standIns.rounds || []).filter((r) => typeof r[1] === 'string' && r[1].length > 0).length
            : 0,
          hasDiy: Boolean(gold.diy),
          diyShopDraws: gold.diy
            ? (gold.diy.rounds || []).reduce((acc, r) => acc + (r[1] ? r[1].split(' ').filter(Boolean).length : 0), 0)
            : 0,
          diyFieldedRounds: gold.diy
            ? (gold.diy.rounds || []).filter((r) => typeof r[2] === 'string' && r[2].length > 0).length
            : 0,
        }
      : null,
  });
}

const payload = {
  formatVersion: 1,
  family: 'matches',
  scenarioCount: exported.length,
  scenarios: exported,
};

const jsonStr = JSON.stringify(payload);
mkdirSync(dirname(OUT_PATH), { recursive: true });
writeFileSync(OUT_PATH, jsonStr);

console.log(
  `export_match_specs: wrote ${OUT_PATH} (${(Buffer.byteLength(jsonStr, 'utf8') / 1024).toFixed(1)} KiB) — ` +
  `${exported.length} match scenarios exported.`,
);
