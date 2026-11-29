// js/adapters/grid.js — Production drop-in replacement for Stronghold-Protocol's server/sim/grid.js
// Backed by pure C23 ShGrid (SPFA flow field + preference smoothing + Bresenham LOS + prewarm)
// with automatic safe JS fallback when the native addon is unavailable.

import { loadNative } from '../native.js';
import { HEIGHT_CODE, BUILD_CODE, PASS_CODE, TERRAIN_CODE, SPECIAL_CODE } from '../backend.js';
import { hypot } from './detmath.js';

const native = loadNative();
export const usingNative = !!(
  native &&
  typeof native.gridCreate === 'function' &&
  typeof native.gridWaypoints === 'function' &&
  typeof native.gridFindPath === 'function' &&
  typeof native.gridFieldLength === 'function' &&
  typeof native.gridStraightClear === 'function'
);

const ROWS = 19;
const COLS = 21;
const N_TILES = ROWS * COLS;

export const OBSTACLE_COST = 1000;
export const OB_BLOCK = 1;
export const OB_CRATE = 2;

const FOUR_WAYS = [[1, 0], [0, 1], [-1, 0], [0, -1]];
const FIELD_CACHE_MAX = 64;

export const DEFAULT_LEGEND = Object.freeze({
  '#': { height: 'HIGH', build: 'NONE', pass: 'FLY', key: 'tile_forbidden' },
  X: { height: 'HIGH', build: 'NONE', pass: 'NONE', key: 'tile_forbidden' },
  r: { height: 'LOW', build: 'ALL', pass: 'ALL', key: 'tile_road' },
  R: { height: 'LOW', build: 'NONE', pass: 'ALL', key: 'tile_road' },
  f: { height: 'LOW', build: 'NONE', pass: 'ALL', key: 'tile_floor' },
  p: { height: 'LOW', build: 'NONE', pass: 'ALL', key: 'tile_floor' },
  h: { height: 'HIGH', build: 'RANGED', pass: 'FLY', key: 'tile_wall' },
  b: { height: 'LOW', build: 'ALL', pass: 'FLY', key: 'tile_fence_bound' },
  a: { height: 'HIGH', build: 'NONE', pass: 'FLY', key: 'tile_achand' },
  A: { height: 'HIGH', build: 'NONE', pass: 'FLY', key: 'tile_achand' },
  S: { height: 'LOW', build: 'NONE', pass: 'ALL', key: 'tile_start', special: 'start' },
  E: { height: 'LOW', build: 'NONE', pass: 'ALL', key: 'tile_end', special: 'end' },
  I: { height: 'LOW', build: 'NONE', pass: 'ALL', key: 'tile_telin', special: 'telin' },
  O: { height: 'LOW', build: 'NONE', pass: 'ALL', key: 'tile_telout', special: 'telout' },
  m: { height: 'LOW', build: 'ALL', pass: 'ALL', key: 'tile_mire', terrain: 'mire' },
  g: { height: 'LOW', build: 'ALL', pass: 'ALL', key: 'tile_smog', terrain: 'smog' },
  d: { height: 'LOW', build: 'NONE', pass: 'ALL', key: 'tile_deepsea', terrain: 'deepsea' },
  i: { height: 'LOW', build: 'ALL', pass: 'ALL', key: 'tile_infection', terrain: 'infection' },
  z: { height: 'LOW', build: 'ALL', pass: 'ALL', key: 'tile_speedup', terrain: 'speedup' },
  w: { height: 'LOW', build: 'ALL', pass: 'ALL', key: 'tile_duel_grassland', terrain: 'duelGrass' },
});

export const DEPLOY_REFUSED_TILES = Object.freeze(new Set(['tile_deepsea']));

const TERRAIN_BY_KEY = {
  tile_mire: 'mire',
  tile_smog: 'smog',
  tile_deepsea: 'deepsea',
  tile_infection: 'infection',
  tile_deepwater: 'deepsea',
  tile_speedup: 'speedup',
  tile_duel_grassland: 'duelGrass',
};
const SPECIAL_BY_KEY = {
  tile_start: 'start',
  tile_end: 'end',
  tile_telin: 'telin',
  tile_telout: 'telout',
};

function normPass(v) {
  if (v === true) return 'ALL';
  if (v === false) return 'NONE';
  const s = String(v ?? '').toUpperCase();
  if (s === 'ALL' || s === 'GROUND' || s === 'WALK') return 'ALL';
  if (s.includes('FLY')) return 'FLY';
  if (s === 'NONE' || s === '') return 'NONE';
  return 'ALL';
}

export function normalizeLegendEntry(glyph, e) {
  const base = DEFAULT_LEGEND[glyph] || { height: 'LOW', build: 'NONE', pass: 'ALL', key: 'tile_floor' };
  if (!e || typeof e !== 'object') return { ...base, glyph };
  const key = e.tileKey ?? e.key ?? e.tile ?? base.key;
  const heightRaw = e.height ?? e.heightType;
  const height = heightRaw == null ? base.height : (/HIGH/i.test(String(heightRaw)) ? 'HIGH' : 'LOW');
  const buildRaw = e.build ?? e.buildable ?? e.buildableType;
  const build = DEPLOY_REFUSED_TILES.has(key)
    ? 'NONE'
    : buildRaw == null ? base.build : (buildRaw === true ? 'ALL' : buildRaw === false ? 'NONE' : String(buildRaw).toUpperCase());
  let pass;
  if (e.pass != null) pass = normPass(e.pass);
  else if (e.passable != null || e.passableMask != null) pass = normPass(e.passable ?? e.passableMask);
  else if (e.groundPassable != null) pass = e.groundPassable ? 'ALL' : (e.flyPassable === false ? 'NONE' : 'FLY');
  else pass = base.pass;
  const terrain = e.terrain ?? TERRAIN_BY_KEY[key] ?? base.terrain ?? null;
  const special = e.special ?? SPECIAL_BY_KEY[key] ?? base.special ?? null;
  return { glyph, key, height, build, pass, terrain, special };
}

const EMPTY_TILE = Object.freeze({
  glyph: 'X', key: 'tile_forbidden', height: 'HIGH', build: 'NONE', pass: 'NONE', terrain: null, special: null,
});

function isBlockableTile(t) {
  return t.height === 'LOW' && (t.build === 'ALL' || t.build === 'MELEE');
}

function tileEqualsEmpty(t) {
  return t.height === 'HIGH' && t.build === 'NONE' && t.pass === 'NONE' && !t.terrain && !t.special;
}

export class Grid {
  /**
   * @param {object} stage stage entry (rows bottom-first)
   * @param {{r0:number,r1:number,c0:number,c1:number}} rect inclusive simulation bounds
   */
  constructor(stage, rect) {
    this.stage = stage || {};
    this.rect = rect;
    this.rows = ROWS;
    this.cols = COLS;
    const rows = Array.isArray(this.stage.rows) ? this.stage.rows : [];
    const legend = this.stage.legend || {};
    const cache = new Map();
    const info = (g) => {
      if (!cache.has(g)) cache.set(g, Object.freeze(normalizeLegendEntry(g, legend[g])));
      return cache.get(g);
    };
    this.tiles = new Array(N_TILES);
    this.unblockable = new Uint8Array(N_TILES);
    this.deepWater = new Uint8Array(N_TILES);
    this.obstacle = new Uint8Array(N_TILES);
    this.version = 0;
    this._fields = new Map();
    this._h = usingNative ? native.gridCreate(rect.r0 | 0, rect.r1 | 0, rect.c0 | 0, rect.c1 | 0) : null;

    for (let r = 0; r < ROWS; r++) {
      const line = typeof rows[r] === 'string' ? rows[r] : (Array.isArray(rows[r]) ? rows[r].join('') : '');
      const rowOff = r * COLS;
      for (let c = 0; c < COLS; c++) {
        const g = line[c];
        const t = g ? info(g) : EMPTY_TILE;
        const k = rowOff + c;
        this.tiles[k] = t;
        this.unblockable[k] = t.pass === 'ALL' && !isBlockableTile(t) ? 1 : 0;
        this.deepWater[k] = t.pass === 'ALL' && t.terrain === 'deepsea' ? 1 : 0;
        if (this._h && !tileEqualsEmpty(t)) {
          native.gridSetTile(
            this._h, r, c,
            HEIGHT_CODE[t.height] ?? 0,
            BUILD_CODE[t.build] ?? 0,
            PASS_CODE[t.pass] ?? 2,
            TERRAIN_CODE[t.terrain ?? 'none'] ?? 0,
            SPECIAL_CODE[t.special ?? 'none'] ?? 0,
          );
        }
      }
    }
    if (this._h) native.gridFinalize(this._h);
  }

  get isNative() { return this._h !== null; }

  key(r, c) { return r * COLS + c; }
  inBounds(r, c) { return r >= 0 && r < ROWS && c >= 0 && c < COLS; }
  inRect(r, c) { const R = this.rect; return r >= R.r0 && r <= R.r1 && c >= R.c0 && c <= R.c1; }
  tile(r, c) { return this.inBounds(r, c) ? this.tiles[r * COLS + c] : EMPTY_TILE; }

  groundPassable(r, c, ignoreObstacles = false) {
    if (!this.inRect(r, c)) return false;
    const k = r * COLS + c;
    if (this.tiles[k].pass !== 'ALL') return false;
    return ignoreObstacles || !this.obstacle[k];
  }

  walkable(r, c, ignoreObstacles = false) {
    if (!this.inRect(r, c)) return false;
    const k = r * COLS + c;
    if (this.tiles[k].pass !== 'ALL') return false;
    return ignoreObstacles || !(this.obstacle[k] & OB_BLOCK);
  }

  flyPassable(r, c) { return this.inRect(r, c) && this.tile(r, c).pass !== 'NONE'; }

  /** Convenience passability check matching groundPassable / flyPassable. */
  canPass(r, c, { fly = false, ignoreObstacles = false } = {}) {
    return fly ? this.flyPassable(r, c) : this.groundPassable(r, c, ignoreObstacles);
  }

  canStand(r, c, { ranged = false } = {}) {
    const t = this.tile(r, c);
    if (t.build === 'NONE') return false;
    if (ranged) return t.build === 'ALL' || t.build === 'RANGED' || (t.height === 'LOW' && t.build === 'MELEE');
    if (this.inBounds(r, c) && (this.obstacle[r * COLS + c] & OB_BLOCK)) return false;
    return t.height === 'LOW' && (t.build === 'ALL' || t.build === 'MELEE');
  }

  isLow(r, c) { return this.tile(r, c).height === 'LOW'; }
  blockable(r, c) { return isBlockableTile(this.tile(r, c)); }

  setObstacle(r, c, on, kind = 'block') {
    if (!this.inBounds(r, c)) return;
    const k = r * COLS + c;
    const bit = kind === 'crate' ? OB_CRATE : OB_BLOCK;
    const v = on ? (this.obstacle[k] | bit) : (this.obstacle[k] & ~bit);
    if (this.obstacle[k] === v) return;
    this.obstacle[k] = v;
    this.version++;
    this._fields.clear();
    if (this._h) native.gridSetObstacle(this._h, r | 0, c | 0, !!on, kind === 'crate');
  }

  isObstacle(r, c) { return this.inBounds(r, c) && this.obstacle[r * COLS + c] !== 0; }
  isCrate(r, c) { return this.inBounds(r, c) && (this.obstacle[r * COLS + c] & OB_CRATE) !== 0; }
  isBlocked(r, c) { return this.inBounds(r, c) && (this.obstacle[r * COLS + c] & OB_BLOCK) !== 0; }

  specialTiles(kind) {
    const out = [];
    const R = this.rect;
    for (let r = R.r0; r <= R.r1; r++) {
      for (let c = R.c0; c <= R.c1; c++) {
        if (this.tile(r, c).special === kind) out.push([r, c]);
      }
    }
    return out;
  }

  /** Prewarm all end-tile flow fields in C23 (or JS fallback). */
  prewarm() {
    if (this._h && typeof native.gridPrewarm === 'function') {
      native.gridPrewarm(this._h);
      return;
    }
    for (const [er, ec] of this.specialTiles('end')) {
      for (const allowDiagonal of [true, false]) {
        for (const ignoreObstacles of [false, true]) {
          this.flowField(er, ec, { allowDiagonal, ignoreObstacles });
        }
      }
    }
  }

  flowField(er, ec, { allowDiagonal = true, ignoreObstacles = false } = {}) {
    er |= 0; ec |= 0;
    const ck = `${er},${ec},${allowDiagonal ? 1 : 0},${ignoreObstacles ? 1 : 0}`;
    const hit = this._fields.get(ck);
    if (hit) return hit;
    const f = this._h
      ? this._buildFieldNative(er, ec, allowDiagonal, ignoreObstacles)
      : this._buildFieldJs(er, ec, allowDiagonal, ignoreObstacles);
    if (this._fields.size >= FIELD_CACHE_MAX) this._fields.delete(this._fields.keys().next().value);
    this._fields.set(ck, f);
    return f;
  }

  _buildFieldNative(er, ec, allowDiagonal, ignore) {
    const f = {
      dest: -1, dist: null, next: null, len: null,
      version: this.version, allowDiagonal, ignore, _er: er, _ec: ec,
    };
    const dist = new Int32Array(N_TILES).fill(-1);
    const next = new Int32Array(N_TILES).fill(-1);
    if (!this.inBounds(er, ec)) {
      f.dist = dist;
      f.next = next;
      return f;
    }
    const dest = er * COLS + ec;
    f.dest = dest;
    dist[dest] = 0;

    const r0 = Math.max(0, this.rect.r0 | 0);
    const r1 = Math.min(ROWS - 1, this.rect.r1 | 0);
    const c0 = Math.max(0, this.rect.c0 | 0);
    const c1 = Math.min(COLS - 1, this.rect.c1 | 0);
    for (let r = r0; r <= r1; r++) {
      const rowOff = r * COLS;
      for (let c = c0; c <= c1; c++) {
        const k = rowOff + c;
        if (dist[k] >= 0) continue;
        if (this.tiles[k].pass !== 'ALL') continue;
        if (!ignore && (this.obstacle[k] & OB_BLOCK)) continue;
        const wp = native.gridWaypoints(this._h, r, c, er, ec, allowDiagonal, ignore);
        if (!wp || wp.length < 2) continue;
        for (let i = 0; i < wp.length - 1; i++) {
          const a = wp[i][0] * COLS + wp[i][1];
          const b = wp[i + 1][0] * COLS + wp[i + 1][1];
          if (dist[a] >= 0) break;
          dist[a] = 1;
          next[a] = b;
        }
      }
    }
    f.dist = dist;
    f.next = next;
    return f;
  }

  _buildFieldJs(er, ec, allowDiagonal, ignore) {
    const f = {
      dest: -1, dist: null, parent: null, pen: null, next: null, official: null,
      cost: null, deep: null, len: null, version: this.version, allowDiagonal, ignore,
    };
    if (!this.inBounds(er, ec)) {
      const none = new Int32Array(N_TILES).fill(-1);
      return Object.assign(f, {
        dist: none, parent: none, next: none, official: none,
        pen: new Int32Array(N_TILES), cost: new Int32Array(N_TILES), deep: new Int32Array(N_TILES),
      });
    }
    const dest = er * COLS + ec;
    f.dest = dest;
    const unb = this.unblockable;
    const official = this._spfaJs(dest, ignore, null);
    const pref = this._spfaJs(dest, ignore, unb);
    const dist = pref.dist;
    const walk = (r, c) => this.walkable(r, c, ignore) && (ignore || !(this.obstacle[r * COLS + c] & OB_CRATE));
    const ray = allowDiagonal ? bresenhamClear : segmentClear;
    const nextO = smoothChains(official.parent, dist, (a, b) => ray(a, b, walk), null);
    const onChain = new Int32Array(N_TILES).fill(-1);
    let from = -1, to = -1;
    const walkP = (r, c) => {
      if (!walk(r, c)) return false;
      const k = r * COLS + c;
      return !unb[k] || (onChain[k] === from && dist[k] >= dist[to]);
    };
    const nextP = smoothChains(
      pref.parent, dist,
      (a, b) => { from = a; to = b; return ray(a, b, walkP); },
      (n) => { for (let x = n, g = N_TILES; x >= 0 && g-- > 0; x = pref.parent[x]) onChain[x] = n; },
    );
    const order = [];
    for (let k = 0; k < N_TILES; k++) if (dist[k] >= 0) order.push(k);
    order.sort((a, b) => dist[a] - dist[b] || a - b);
    const through = (a, b) => { let n = -unb[a]; crossTiles(a, b, (r, c) => { n += unb[r * COLS + c]; }); return n; };
    const deepW = this.deepWater;
    const wet = (a, b) => { let n = -deepW[a]; crossTiles(a, b, (r, c) => { n += deepW[r * COLS + c]; }); return n; };
    const next = new Int32Array(N_TILES).fill(-1);
    const cost = new Int32Array(N_TILES);
    const deep = new Int32Array(N_TILES);
    for (const k of order) {
      const o = nextO[k], p = nextP[k];
      if (o < 0) continue;
      let use = o, best = through(k, o) + cost[o], bestWet = wet(k, o) + deep[o];
      if (p >= 0 && p !== o) {
        const cp = through(k, p) + cost[p], wp = wet(k, p) + deep[p];
        if (wp <= bestWet && (cp < best || (cp === best && next[o] === p && onSegment(k, o, p)))) {
          use = p; best = cp; bestWet = wp;
        }
      }
      next[k] = use;
      cost[k] = best;
      deep[k] = bestWet;
    }
    return Object.assign(f, { dist, parent: pref.parent, pen: pref.pen, next, official: nextO, cost, deep });
  }

  _spfaJs(dest, ignore, penalty) {
    const dist = new Int32Array(N_TILES).fill(-1);
    const parent = new Int32Array(N_TILES).fill(-1);
    const pen = new Int32Array(N_TILES);
    const inQ = new Uint8Array(N_TILES);
    const q = new Int32Array(N_TILES * 4 + 8);
    let qh = 0, qt = 0;
    const push = (k) => {
      if (qt >= q.length) { q.copyWithin(0, qh, qt); qt -= qh; qh = 0; }
      q[qt++] = k;
    };
    dist[dest] = 0;
    push(dest);
    inQ[dest] = 1;
    while (qh < qt) {
      const cur = q[qh++];
      inQ[cur] = 0;
      const r = (cur / COLS) | 0, c = cur - r * COLS;
      for (let i = 0; i < 4; i++) {
        const nr = r + FOUR_WAYS[i][0], nc = c + FOUR_WAYS[i][1];
        if (!this.walkable(nr, nc, ignore)) continue;
        const nb = nr * COLS + nc;
        const nd = dist[cur] + (!ignore && (this.obstacle[nb] & OB_CRATE) ? OBSTACLE_COST : 1);
        const np = penalty ? pen[cur] + penalty[nb] : 0;
        if (dist[nb] < 0 || nd < dist[nb] || (nd === dist[nb] && np < pen[nb])) {
          dist[nb] = nd;
          pen[nb] = np;
          parent[nb] = cur;
          if (!inQ[nb]) { push(nb); inQ[nb] = 1; }
        }
      }
    }
    return { dist, parent, pen };
  }

  fieldLength(f, k) {
    if (!f || k < 0 || k >= N_TILES || f.dist[k] < 0) return Infinity;
    if (!f.len) f.len = new Float64Array(N_TILES).fill(-1);
    if (f.len[k] >= 0) return f.len[k];
    if (this._h && f._er !== undefined && f.version === this.version) {
      const val = native.gridFieldLength(this._h, f._er, f._ec, k | 0, f.allowDiagonal, f.ignore);
      f.len[k] = val;
      return val;
    }
    const stack = [];
    let x = k;
    while (x >= 0 && f.len[x] < 0) {
      if (x === f.dest || f.next[x] < 0) { f.len[x] = 0; break; }
      stack.push(x);
      x = f.next[x];
      if (stack.length > N_TILES) return Infinity;
    }
    for (let i = stack.length - 1; i >= 0; i--) {
      const a = stack[i], b = f.next[a];
      const ar = (a / COLS) | 0, ac = a - ar * COLS, br = (b / COLS) | 0, bc = b - br * COLS;
      f.len[a] = f.len[b] + hypot(br - ar, bc - ac);
    }
    return f.len[k];
  }

  waypoints(sr, sc, er, ec, { ignoreObstacles = false, allowDiagonal = true } = {}) {
    if (!this.inBounds(sr, sc) || !this.inBounds(er, ec)) return null;
    if (this._h) {
      return native.gridWaypoints(this._h, sr | 0, sc | 0, er | 0, ec | 0, allowDiagonal, ignoreObstacles);
    }
    const start = sr * COLS + sc;
    const goal = er * COLS + ec;
    if (start === goal) return [[sr, sc]];
    const f = this.flowField(er, ec, { ignoreObstacles, allowDiagonal });
    if (f.dist[start] < 0) return null;
    const out = [[sr, sc]];
    let k = start, guard = N_TILES;
    while (k !== goal && guard-- > 0) {
      k = f.next[k];
      if (k < 0) return null;
      out.push([(k / COLS) | 0, k % COLS]);
    }
    return out;
  }

  findPath(sr, sc, er, ec, { ignoreObstacles = false } = {}) {
    if (!this.inBounds(sr, sc) || !this.inBounds(er, ec)) return null;
    if (this._h) {
      return native.gridFindPath(this._h, sr | 0, sc | 0, er | 0, ec | 0, ignoreObstacles);
    }
    const wp = this.waypoints(sr, sc, er, ec, { ignoreObstacles });
    if (!wp) return null;
    const out = [wp[0]];
    for (let i = 1; i < wp.length; i++) {
      const seg = bresenhamTiles(wp[i - 1], wp[i]);
      for (let j = 1; j < seg.length; j++) out.push(seg[j]);
    }
    return out;
  }

  straightClear(x, y, p) {
    return straightClear(this, x, y, p);
  }

  static pathLength(pts) {
    let len = 0;
    for (let i = 1; i < pts.length; i++) len += hypot(pts[i][0] - pts[i - 1][0], pts[i][1] - pts[i - 1][1]);
    return len;
  }
}

function smoothChains(parent, dist, los, begin) {
  const N = parent.length;
  const next = new Int32Array(parent);
  for (let n = 0; n < N; n++) {
    if (dist[n] < 0 || next[n] < 0) continue;
    if (begin) begin(n);
    let b = next[n];
    while (next[b] >= 0 && los(n, next[b])) b = next[b];
    next[n] = b;
  }
  return next;
}

function onSegment(a, b, c) {
  const ar = (a / COLS) | 0, ac = a - ar * COLS;
  const br = (b / COLS) | 0, bc = b - br * COLS;
  const cr = (c / COLS) | 0, cc = c - cr * COLS;
  return (br - ar) * (cc - ac) === (bc - ac) * (cr - ar) && (br - ar) * (cr - br) + (bc - ac) * (cc - bc) > 0;
}

function bresenhamClear(a, b, clear) {
  let r = (a / COLS) | 0, c = a - r * COLS;
  const r1 = (b / COLS) | 0, c1 = b - r1 * COLS;
  const dr = Math.abs(r1 - r), dc = Math.abs(c1 - c);
  const sr = r1 > r ? 1 : -1, sc = c1 > c ? 1 : -1;
  let err = dc - dr;
  if (!clear(r, c)) return false;
  while (r !== r1 || c !== c1) {
    const e2 = 2 * err;
    let nr = r, nc = c;
    if (e2 > -dr) { err -= dr; nc += sc; }
    if (e2 < dc) { err += dc; nr += sr; }
    if (nr !== r && nc !== c && !(clear(nr, c) && clear(r, nc))) return false;
    r = nr; c = nc;
    if (!clear(r, c)) return false;
  }
  return true;
}

function segmentClear(a, b, clear) {
  let r = (a / COLS) | 0, c = a - r * COLS;
  const r1 = (b / COLS) | 0, c1 = b - r1 * COLS;
  if (r !== r1 && c !== c1) return false;
  const sr = Math.sign(r1 - r), sc = Math.sign(c1 - c);
  if (!clear(r, c)) return false;
  while (r !== r1 || c !== c1) {
    r += sr; c += sc;
    if (!clear(r, c)) return false;
  }
  return true;
}

export function bresenhamTiles(a, b) {
  let [r, c] = a;
  const [r1, c1] = b;
  const dr = Math.abs(r1 - r), dc = Math.abs(c1 - c);
  const sr = r1 > r ? 1 : -1, sc = c1 > c ? 1 : -1;
  let err = dc - dr;
  const out = [[r, c]];
  let guard = 256;
  while ((r !== r1 || c !== c1) && guard-- > 0) {
    const e2 = 2 * err;
    if (e2 > -dr) { err -= dr; c += sc; }
    if (e2 < dc) { err += dc; r += sr; }
    out.push([r, c]);
  }
  return out;
}

function crossTiles(a, b, fn) {
  let r = (a / COLS) | 0, c = a - r * COLS;
  const r1 = (b / COLS) | 0, c1 = b - r1 * COLS;
  const dy = Math.abs(r1 - r), dx = Math.abs(c1 - c);
  const sr = r1 > r ? 1 : -1, sc = c1 > c ? 1 : -1;
  if (fn(r, c) === false) return false;
  for (let kx = 1, ky = 1; r !== r1 || c !== c1;) {
    const tx = kx <= dx ? (2 * kx - 1) * dy : Infinity;
    const ty = ky <= dy ? (2 * ky - 1) * dx : Infinity;
    if (tx === ty) { c += sc; r += sr; kx++; ky++; } else if (tx < ty) { c += sc; kx++; } else { r += sr; ky++; }
    if (fn(r, c) === false) return false;
  }
  return true;
}

export function segmentTiles(a, b) {
  const out = [];
  crossTiles(a[0] * COLS + a[1], b[0] * COLS + b[1], (r, c) => { out.push([r, c]); });
  return out;
}

export function straightClear(g, x, y, p) {
  if (usingNative && g && g._h && Number.isInteger(p.x) && Number.isInteger(p.y)) {
    return native.gridStraightClear(g._h, x, y, p.y, p.x);
  }
  let c = Math.round(x), r = Math.round(y);
  const dx = p.x - x, dy = p.y - y;
  const sc = dx > 0 ? 1 : -1, sr = dy > 0 ? 1 : -1;
  const ddx = dx !== 0 ? Math.abs(1 / dx) : Infinity, ddy = dy !== 0 ? Math.abs(1 / dy) : Infinity;
  let tx = dx !== 0 ? (c + 0.5 * sc - x) / dx : Infinity;
  let ty = dy !== 0 ? (r + 0.5 * sr - y) / dy : Infinity;
  const clear = (rr, cc) => (rr === p.y && cc === p.x) || (g.walkable(rr, cc) && !(g.obstacle[rr * COLS + cc] & OB_CRATE));
  for (let guard = 4 * COLS; guard > 0 && (r !== p.y || c !== p.x); guard--) {
    if (tx >= 1 && ty >= 1) break;
    if (Math.abs(tx - ty) < 1e-9) {
      if (!clear(r, c + sc) || !clear(r + sr, c)) return false;
      c += sc; r += sr; tx += ddx; ty += ddy;
    } else if (tx < ty) { c += sc; tx += ddx; } else { r += sr; ty += ddy; }
    if (!clear(r, c)) return false;
  }
  return true;
}
