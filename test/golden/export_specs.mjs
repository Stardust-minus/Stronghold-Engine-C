#!/usr/bin/env node
// test/golden/export_specs.mjs — One-time canonical battle spec & digest exporter for test_golden_c.
//
// Reads official golden battle scenarios and digests from $SP_ROOT (Stronghold-Protocol) and writes
// a single self-contained JSON file ($GOLDEN_SPECS_OUT or /tmp/sh_golden_specs.json) that the
// pure-C23 standalone runner (test/c/test_golden_c.c) executes with ZERO Node.js at runtime.
//
// Usage:
//   SP_ROOT=/path/to/Stronghold-Protocol node test/golden/export_specs.mjs
//   SP_ROOT=/path/to/Stronghold-Protocol GOLDEN_SPECS_OUT=/tmp/sh_golden_specs.json \
//     node test/golden/export_specs.mjs [--families fields,bonds,roster,standins,diy] [--out <path>]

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

const DEFAULT_OUT = process.env.GOLDEN_SPECS_OUT
  ? resolve(process.env.GOLDEN_SPECS_OUT)
  : process.env.GOLDEN_SPECS_DIR
    ? resolve(process.env.GOLDEN_SPECS_DIR, 'sh_golden_specs.json')
    : '/tmp/sh_golden_specs.json';

const OUT_PATH = resolve(argValue('--out') || DEFAULT_OUT);

const DEFAULT_BATTLE_FAMILIES = ['fields', 'bonds', 'roster', 'standins', 'diy'];
const famArg = argValue('--families');
const BATTLE_FAMILIES = famArg
  ? famArg.split(',').map((s) => s.trim()).filter(Boolean)
  : DEFAULT_BATTLE_FAMILIES;

if (!existsSync(join(SP_ROOT, 'tools/golden.mjs'))) {
  console.error(`ERROR: Stronghold-Protocol not found at SP_ROOT=${SP_ROOT}`);
  console.error('Set SP_ROOT=/path/to/Stronghold-Protocol and re-run.');
  process.exit(2);
}

const spUrl = (rel) => pathToFileURL(resolve(SP_ROOT, rel)).href;

const [
  goldenMod,
  specMod,
  simdataMod,
  dataMod,
  profMod,
  potMod,
] = await Promise.all([
  import(spUrl('tools/golden.mjs')),
  import(spUrl('server/sim/spec.js')),
  import(spUrl('server/sim/simdata.js')),
  import(spUrl('server/data.js')),
  import(spUrl('server/sim/professions.js')),
  import(spUrl('shared/potential.js')),
]);

const { scenariosOf, loadGolden, storedDigests } = goldenMod;
const { buildBattleSpec, withUnitLoadouts } = specMod;
const { DataSource } = simdataMod;
const { getData } = dataMod;
const { resolveProfile } = profMod;
const { isPotential, isCultivate } = potMod;

const QUIET = Object.freeze({ warn() {}, error() {}, info() {}, log() {}, debug() {} });
const liveData = getData({ log: QUIET });
const ds = new DataSource(liveData, null);

function finNum(v, fallback = 0) {
  return typeof v === 'number' && Number.isFinite(v) ? v : fallback;
}

function cleanBb(bb) {
  if (!bb || typeof bb !== 'object') return {};
  const out = {};
  for (const [k, v] of Object.entries(bb)) {
    if (typeof v === 'number' && Number.isFinite(v)) out[k] = v;
  }
  return out;
}

function serializeProfile(def) {
  let prof = null;
  try {
    prof = resolveProfile(def);
  } catch {
    prof = null;
  }
  const p = prof || {};
  return {
    ranged: (p.attack ?? def.attackKind) === 'ranged' || (def.position === 'RANGED'),
    dmgType: p.dmgType ?? def.dmgType ?? 'phys',
    projectile: p.projectile ?? def.projectile ?? 'none',
    canHitFly: Boolean(p.canHitFly ?? def.canHitFly),
    groundOnly: Boolean(p.groundOnly),
    noAttack: Boolean(p.noAttack || (!p.noAttackUnlessSkill && (def.attackKind === 'none' || def.dmgType === 'none'))),
    noAttackUnlessSkill: Boolean(p.noAttackUnlessSkill),
    allInRange: Boolean(p.allInRange),
    rangeAoe: Boolean(p.rangeAoe),
    hitAllBlocked: Boolean(p.hitAllBlocked),
    isHeal: (p.dmgType ?? def.dmgType) === 'heal' || Boolean(p.heal),
    healAll: Boolean(p.heal && p.heal.mode === 'multi' && !(p.heal.count > 0)),
    maxTargets: finNum(p.maxTargets ?? (p.heal?.count), 1),
    multiHit: finNum(p.hits, 1),
    splashRadius: finNum(p.splashRadius ?? def.splashRadius, 0),
    splashMul: finNum(p.splashScale, 1),
    priority: p.priority ?? def.targetPriority ?? null,
  };
}

function serializeSkill(sk) {
  if (!sk || typeof sk !== 'object') return null;
  const trig = sk.trigger && typeof sk.trigger === 'object' ? sk.trigger : null;
  const tgrid = trig?.grid ?? trig?.customRangeGrid ?? sk.rangeGrid ?? null;
  return {
    id: sk.id ?? null,
    index: Number.isInteger(sk.index) ? sk.index : null,
    skillType: sk.skillType ?? 'MANUAL',
    spType: sk.spType ?? 'time',
    spCost: finNum(sk.spCost, 0),
    initSp: finNum(sk.initSp, 0),
    duration: finNum(sk.duration, 0),
    maxCharges: finNum(sk.maxCharges, 1),
    triggerRule: trig?.rule ?? null,
    triggerGrid: serializeRangeGrid(tgrid),
    bb: cleanBb(sk.bb),
  };
}

function serializeRangeGrid(rg) {
  if (!Array.isArray(rg)) return [];
  const out = [];
  for (const pt of rg) {
    if (Array.isArray(pt) && pt.length >= 2 && Number.isFinite(pt[0]) && Number.isFinite(pt[1])) {
      out.push([Math.trunc(pt[0]), Math.trunc(pt[1])]);
    } else if (pt && typeof pt === 'object' && Number.isFinite(pt.row) && Number.isFinite(pt.col)) {
      out.push([Math.trunc(pt.row), Math.trunc(pt.col)]);
    }
  }
  return out;
}

function resolveUnitForC(view, playerUnits, u) {
  if (u.kind === 'token') {
    const ownerInp = u.ownerUid != null ? playerUnits.find((x) => x.kind !== 'token' && x.uid === u.ownerUid) : null;
    let ownerDefId = ownerInp ? ownerInp.chessId : null;
    let ownerLoadout = null;
    if (ownerInp) {
      ownerLoadout = { skillIndex: ownerInp.skillIndex ?? null, moduleId: ownerInp.moduleId ?? null };
      if (ownerInp.standIn === true) ownerLoadout.standIn = true;
      if (ownerInp.diy) ownerLoadout.diy = ownerInp.diy;
      if (ownerInp.standIn !== true && isPotential(ownerInp.potential)) ownerLoadout.potential = ownerInp.potential;
    }
    const tokenId = u.tokenId ?? u.chessId;
    const def = view.getToken ? view.getToken(tokenId, ownerDefId, ownerLoadout) : null;
    if (!def) return null;
    const st = def.stats || {};
    return {
      defId: def.id ?? tokenId,
      charId: def.charId ?? def.id ?? tokenId,
      baseId: def.id ?? tokenId,
      tier: 0,
      golden: false,
      profession: def.profession ?? 'TOKEN',
      subProf: def.subProf ?? '',
      positionGround: def.position !== 'RANGED',
      stats: {
        maxHp: finNum(st.maxHp, 100),
        atk: finNum(st.atk, 0),
        def: finNum(st.def, 0),
        res: finNum(st.res, 0),
        aspd: finNum(st.aspd, 100),
        bat: finNum(st.bat, 1.0),
        blockCnt: finNum(st.blockCnt, 0),
        cost: finNum(st.cost, 0),
        respawnTime: finNum(st.respawnTime, 0),
        spRecovery: finNum(st.spRecovery, 1),
        tauntLevel: finNum(st.tauntLevel, 0),
        massLevel: finNum(st.massLevel, 0),
        hpRecoveryPerSec: finNum(st.hpRecoveryPerSec, 0),
      },
      cultMul: { atk: 1, def: 1, hp: 1 },
      profile: serializeProfile(def),
      rangeGrid: serializeRangeGrid(def.rangeGrid),
      bonds: [],
      garrisons: [],
      skill: serializeSkill(def.skill),
      talents: (def.talents || []).map((t) => cleanBb(t && t.bb)).filter((b) => Object.keys(b).length > 0),
    };
  }

  const lo = { skillIndex: u.skillIndex ?? null, moduleId: u.moduleId ?? null };
  if (u.standIn === true) lo.standIn = true;
  if (u.diy && typeof u.diy === 'object') lo.diy = u.diy;
  if (u.standIn !== true && isPotential(u.potential)) lo.potential = u.potential;
  const def = view.getChess(u.chessId, lo);
  if (!def) return null;
  const st = def.stats || {};

  let cult = { atk: 1, def: 1, hp: 1 };
  if (isCultivate(u.cultivate) && !def.standInFor && !def.raw?.diyProto) {
    const m = ds.cultivateMul(u.cultivate);
    if (m) {
      cult = {
        atk: finNum(m.atk, 1),
        def: finNum(m.def, 1),
        hp: finNum(m.maxHp ?? m.hp, 1),
      };
    }
  }

  const rawGarrisons = Array.isArray(def.raw?.garrisonIds)
    ? def.raw.garrisonIds
    : (Array.isArray(def.raw?.garrisons) ? def.raw.garrisons : []);
  const garrisonIds = rawGarrisons
    .map((g) => (typeof g === 'string' ? g : (g && (g.garrisonId || g.id))))
    .filter((id) => typeof id === 'string' && id.length > 0);

  const rawMod = def.raw?.module;
  const modActive = Boolean(rawMod && rawMod.active && rawMod.id);
  const defSkillRec = Array.isArray(def.raw?.skills)
    ? def.raw.skills.find((s) => s && s.isDefault)
    : null;

  return {
    defId: def.id ?? u.chessId,
    charId: def.charId ?? '',
    baseId: def.baseId ?? def.id ?? u.chessId,
    tier: finNum(def.tier, 1),
    golden: Boolean(def.golden),
    profession: def.profession ?? '',
    subProf: def.subProf ?? '',
    positionGround: def.position !== 'RANGED',
    potential: finNum(def.loadout?.potential ?? u.potential, 1),
    moduleId: modActive ? rawMod.id : null,
    moduleStage: modActive ? finNum(rawMod.level, 1) : 0,
    defaultSkillId: defSkillRec?.id ?? def.skill?.id ?? null,
    traitBb: cleanBb(def.traitBb),
    stats: {
      maxHp: finNum(st.maxHp, 1000),
      atk: finNum(st.atk, 100),
      def: finNum(st.def, 100),
      res: finNum(st.res, 0),
      aspd: finNum(st.aspd, 100),
      bat: finNum(st.bat, 1.0),
      blockCnt: finNum(st.blockCnt, 1),
      cost: finNum(st.cost, 10),
      respawnTime: finNum(st.respawnTime, 60),
      spRecovery: finNum(st.spRecovery, 1),
      tauntLevel: finNum(st.tauntLevel, 0),
      massLevel: finNum(st.massLevel, 0),
      hpRecoveryPerSec: finNum(st.hpRecoveryPerSec, 0),
    },
    cultMul: cult,
    profile: serializeProfile(def),
    rangeGrid: serializeRangeGrid(def.rangeGrid),
    bonds: Array.isArray(def.bonds) ? def.bonds : [],
    garrisons: garrisonIds,
    skill: serializeSkill(def.skill),
    talents: (def.talents || []).map((t) => cleanBb(t && t.bb)),
  };
}

function serializeExpected(dg) {
  if (!dg) return null;
  let totalLeaks = 0;
  let totalLeaksUncounted = 0;
  let totalDmg = 0;
  let totalBossDmg = 0;
  let totalHeal = 0;
  let totalDeaths = 0;
  const players = {};
  for (const [pid, pp] of Object.entries(dg.players || {})) {
    const leaks = finNum(pp.leaks, 0);
    const leaksUncounted = finNum(pp.leaksUncounted, 0);
    const dmg = finNum(pp.dmg, 0);
    const bossDmg = finNum(pp.bossDmg, 0);
    const heal = finNum(pp.heal, 0);
    const deaths = finNum(pp.deaths, 0);
    totalLeaks += leaks;
    totalLeaksUncounted += leaksUncounted;
    totalDmg += dmg;
    totalBossDmg += bossDmg;
    totalHeal += heal;
    totalDeaths += deaths;
    players[pid] = {
      killed: finNum(pp.killed, 0),
      total: finNum(pp.total, 0),
      leaks,
      leaksUncounted,
      dmg,
      bossDmg,
      heal,
      deaths,
    };
  }
  // Golden unit row:
  // [player, ref, kind, def, skill, module, hp, alive, deploys, kills, dmg, taken, heal, attacks, casts]
  const units = (dg.units || []).map((row) => ({
    player: row[0],
    ref: typeof row[1] === 'number' ? row[1] : -1,
    refStr: String(row[1]),
    kind: row[2],
    def: row[3],
    hp: finNum(row[6], 0),
    alive: row[7] ? 1 : 0,
    deploys: finNum(row[8], 0),
    kills: finNum(row[9], 0),
    dmg: finNum(row[10], 0),
    taken: finNum(row[11], 0),
    heal: finNum(row[12], 0),
    attacks: finNum(row[13], 0),
    casts: row[14] == null ? -1 : finNum(row[14], 0),
  }));
  return {
    reason: dg.reason ?? 'cleared',
    ticks: finNum(dg.ticks, 0),
    time: finNum(dg.time, 0),
    killed: finNum(dg.killed, 0),
    total: finNum(dg.total, 0),
    unspawned: finNum(dg.unspawned, 0),
    leaked: totalLeaks,
    leaksUncounted: totalLeaksUncounted,
    bossHpLeft: dg.bossHpLeft == null ? -1 : finNum(dg.bossHpLeft, -1),
    totalDmg,
    totalBossDmg,
    totalHeal,
    totalDeaths,
    players,
    units,
    enemies: dg.enemies || {},
  };
}

const scenarios = [];
const familyCounts = {};

for (const family of BATTLE_FAMILIES) {
  const list = scenariosOf(family);
  const stored = storedDigests(loadGolden(family));
  familyCounts[family] = 0;

  for (const sc of list) {
    const spec = buildBattleSpec({
      battleId: sc.id,
      fieldId: sc.fieldId ?? 'g',
      kind: sc.kind,
      seed: sc.seed,
      modeId: sc.modeId,
      round: sc.round,
      stageId: sc.stageId,
      rect: sc.rect,
      timeLimit: sc.timeLimit,
      players: sc.players,
      spawns: sc.spawns,
      routes: sc.routes,
      flags: sc.flags,
      enemyOverrides: sc.enemyOverrides ?? {},
      waveId: sc.waveId ?? null,
      bossId: sc.bossId ?? null,
      boss: sc.boss ?? null,
      content: 'full',
    });

    const view = withUnitLoadouts(ds, spec.players);

    const playersOut = spec.players.map((p) => {
      const unitsOut = (p.units || []).map((u) => ({
        uid: u.uid ?? 0,
        kind: u.kind ?? 'chess',
        chessId: u.chessId ?? null,
        tokenId: u.tokenId ?? null,
        ownerUid: u.ownerUid ?? -1,
        row: u.row,
        col: u.col,
        dir: u.dir ?? 'RIGHT',
        items: Array.isArray(u.items) ? u.items : [],
        skillIndex: u.skillIndex ?? null,
        moduleId: u.moduleId ?? null,
        standIn: u.standIn === true,
        diy: u.diy ?? null,
        potential: u.potential ?? null,
        cultivate: u.cultivate ?? null,
        carryState: u.carryState ?? null,
        resolved: resolveUnitForC(view, p.units || [], u),
      }));

      const bondsOut = {};
      for (const [bid, bval] of Object.entries(p.bonds || {})) {
        if (!bval) continue;
        bondsOut[bid] = {
          active: Boolean(bval.active),
          tier: finNum(bval.tier, 0),
          count: finNum(bval.count, 0),
          layers: finNum(bval.layers, 0),
        };
      }

      const effectsOut = (p.playerEffects || [])
        .map((e) => e && (e.data?.effectId || e.key))
        .filter((x) => typeof x === 'string');

      return {
        playerId: p.playerId,
        seat: finNum(p.seat, 0),
        side: p.side === 'R' ? 'R' : 'L',
        colOffset: finNum(p.colOffset, 0),
        coords: p.coords ?? 'board',
        bandId: p.bandId ?? null,
        bonds: bondsOut,
        playerEffects: effectsOut,
        deviceOverrides: p.deviceOverrides || {},
        units: unitsOut,
      };
    });

    const routesOut = (spec.routes || []).map((r) => ({
      motion: r.motion ?? 'WALK',
      allowDiagonal: Boolean(r.allowDiagonal),
      start: Array.isArray(r.start) ? [r.start[0], r.start[1]] : null,
      end: Array.isArray(r.end) ? [r.end[0], r.end[1]] : null,
      checkpoints: Array.isArray(r.checkpoints) ? r.checkpoints : [],
      steps: Array.isArray(r.steps) ? r.steps : [],
    }));

    const spawnsOut = (spec.spawns || []).map((s) => ({
      time: finNum(s.time, 0),
      enemyKey: s.enemyKey,
      routeIndex: finNum(s.routeIndex, 0),
      count: Math.max(1, Math.trunc(finNum(s.count, 1))),
      interval: Math.max(0, finNum(s.interval, 0)),
      tag: s.tag ?? null,
      ownerPlayerId: s.ownerPlayerId ?? null,
      sourcePlayerId: s.sourcePlayerId ?? null,
      countInTotal: typeof s.countInTotal === 'boolean' ? s.countInTotal : null,
      pos: Array.isArray(s.pos) ? [s.pos[0], s.pos[1]] : null,
      mods: {
        hpMul: finNum(s.mods?.hpMul, 1),
        atkMul: finNum(s.mods?.atkMul, 1),
        defMul: finNum(s.mods?.defMul, 1),
        resMul: finNum(s.mods?.resMul, 1),
        speedMul: finNum(s.mods?.speedMul, 1),
        aspdAdd: finNum(s.mods?.aspdAdd, 0),
        bountyCoins: finNum(s.mods?.bountyCoins, 0),
      },
    }));

    const overridesOut = {};
    for (const [ek, ov] of Object.entries(spec.enemyOverrides || {})) {
      if (!ov || !ov.stats) continue;
      overridesOut[ek] = ov.stats;
    }

    scenarios.push({
      id: sc.id,
      family,
      fast: Boolean(sc.fast),
      kind: spec.kind,
      modeId: spec.modeId,
      round: spec.round,
      stageId: spec.stageId,
      seed: spec.seed >>> 0,
      waveId: spec.waveId ?? null,
      bossId: spec.bossId ?? null,
      boss: spec.boss ? { poolHp: finNum(spec.boss.poolHp, 0), poolMax: finNum(spec.boss.poolMax, 0) } : null,
      rect: spec.rect || { r0: 9, r1: 12, c0: 0, c1: 10 },
      timeLimit: spec.timeLimit == null ? -1 : finNum(spec.timeLimit, 180),
      cap: Number.isFinite(sc.cap) ? sc.cap : -1,
      flags: {
        layerGainsEnabled: Boolean(spec.flags?.layerGainsEnabled),
        dpInit: finNum(spec.flags?.dpInit, 10),
        dpPerSec: finNum(spec.flags?.dpPerSec, 1),
        dpMax: finNum(spec.flags?.dpMax, 99),
      },
      routes: routesOut,
      spawns: spawnsOut,
      enemyOverrides: overridesOut,
      players: playersOut,
      expected: serializeExpected(stored ? stored[sc.id] : null),
    });
    familyCounts[family]++;
  }
}

// Inspect matches family metadata (full multi-round matches, not single Battle specs)
let matchesMeta = [];
try {
  const matchList = scenariosOf('matches');
  const matchStored = storedDigests(loadGolden('matches'));
  matchesMeta = matchList.map((m) => ({
    id: m.id,
    fast: Boolean(m.fast),
    mode: m.mode,
    difficulty: m.difficulty,
    bots: m.bots,
    seed: m.seed,
    hasHuman: Boolean(m.human),
    boost: m.boost ?? null,
    expectedEnd: matchStored && matchStored[m.id] ? matchStored[m.id].end : null,
  }));
} catch {
  matchesMeta = [];
}

const payload = {
  formatVersion: 1,
  families: BATTLE_FAMILIES,
  familyCounts,
  scenarioCount: scenarios.length,
  matchesCount: matchesMeta.length,
  matchesMeta,
  scenarios,
};

mkdirSync(dirname(OUT_PATH), { recursive: true });
writeFileSync(OUT_PATH, JSON.stringify(payload));

const bytes = Buffer.byteLength(JSON.stringify(payload), 'utf8');
console.log(
  `export_specs: wrote ${OUT_PATH} (${(bytes / (1024 * 1024)).toFixed(2)} MB) — ` +
  `${scenarios.length} battle scenarios (` +
  Object.entries(familyCounts).map(([k, v]) => `${k}=${v}`).join(', ') +
  `), ${matchesMeta.length} match configs inspected.`,
);
