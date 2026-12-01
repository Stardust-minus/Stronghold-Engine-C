// Pure-C23 startServer() shim for running upstream JS integration & browser E2E tests
// directly against `build/stronghold_server`.

import { spawn } from 'node:child_process';
import fs from 'node:fs';
import net from 'node:net';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ORIG_URL = new URL(import.meta.url).searchParams.get('orig');
const origMod = ORIG_URL ? await import(ORIG_URL) : {};

export const {
  ROOT,
  WS_MAX_PAYLOAD,
  DATA_SHIM_JS,
  MIME,
  COMPRESSIBLE,
  BUILD_INPUTS,
  computeBuildTag,
  buildTag,
  resetBuildTag,
  acceptsGzip,
  pickEncoding,
  parseRange,
  createStaticHandler,
  lanUrls,
  parseTrustProxy,
  parseCombatWorkers,
  parseTrialWorkers,
  roomCodeFromArgv,
} = origMod;

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const ENGINE_ROOT = path.resolve(__dirname, '../..');
const DEFAULT_C_BIN = process.env.C_BIN || path.join(ENGINE_ROOT, 'build/stronghold_server');

async function pickFreePort(host = '127.0.0.1') {
  return new Promise((resolve, reject) => {
    const srv = net.createServer();
    srv.unref();
    srv.on('error', reject);
    srv.listen(0, host, () => {
      const addr = srv.address();
      const port = typeof addr === 'object' && addr ? addr.port : 0;
      srv.close(() => resolve(port));
    });
  });
}

async function waitHealth(url, ms = 12000) {
  const t0 = Date.now();
  while (Date.now() - t0 < ms) {
    try {
      const r = await fetch(`${url}/healthz`);
      if (r.ok) return await r.json();
    } catch {}
    await new Promise((r) => setTimeout(r, 60));
  }
  throw new Error(`C23 stronghold_server failed healthz at ${url}/healthz within ${ms}ms`);
}

export async function startServer(opts = {}) {
  const cBin = process.env.C_BIN || DEFAULT_C_BIN;
  if (!fs.existsSync(cBin)) {
    throw new Error(`C23 server binary not found: ${cBin}`);
  }

  const host = opts.host && opts.host !== '::' && opts.host !== '0.0.0.0' ? opts.host : '127.0.0.1';
  const port = opts.port && Number(opts.port) > 0 ? Number(opts.port) : await pickFreePort(host);
  const repoDir = opts.repoDir || process.env.SP_UPSTREAM_DIR || origMod.ROOT || '';
  const dataDir = opts.dataDir || (repoDir ? path.join(repoDir, 'data') : '');
  const publicDir = opts.publicDir || (repoDir ? path.join(repoDir, 'public') : '');

  const args = [
    '--host', host,
    '--port', String(port),
    '--threads', String(opts.threads || 4),
  ];
  if (repoDir && fs.existsSync(repoDir)) args.push('--repo', repoDir);
  if (dataDir && fs.existsSync(dataDir)) args.push('--data', dataDir);
  if (publicDir && fs.existsSync(publicDir)) args.push('--public', publicDir);
  if (opts.wsCompression === false || opts.wsCompression === 'off') {
    args.push('--ws-compression', 'off');
  }
  const maxSpec = opts.maxSpectators ?? (process.env.SP_MAX_SPECTATORS ? Number(process.env.SP_MAX_SPECTATORS) : null);
  if (maxSpec != null && Number.isInteger(maxSpec) && maxSpec >= 1 && maxSpec <= 8) {
    args.push('--max-spectators', String(maxSpec));
  }
  if (opts.versions && typeof opts.versions === 'object') {
    if (opts.versions.enabled === 'all') {
      args.push('--versions', 'all');
    } else if (Array.isArray(opts.versions.enabled)) {
      args.push('--versions', opts.versions.enabled.join(','));
    } else if (typeof opts.versions.enabled === 'string' && opts.versions.enabled) {
      args.push('--versions', opts.versions.enabled);
    }
    if (typeof opts.versions.default === 'string' && opts.versions.default) {
      args.push('--version-default', opts.versions.default);
    }
  }
  if (Number.isFinite(opts.versionVoteMs) && opts.versionVoteMs > 0) {
    args.push('--version-vote-ms', String(Math.round(opts.versionVoteMs)));
  }
  if (Number.isFinite(opts.versionRetryMs) && opts.versionRetryMs >= 0) {
    args.push('--version-retry-ms', String(Math.round(opts.versionRetryMs)));
  }
  if (opts.client === 'build') {
    args.push('--client', 'build');
  }
  const wsCompRaw = opts.wsCompression ?? process.env.SP_WS_COMPRESSION ?? 'off';
  const wsCompOn = wsCompRaw === true || String(wsCompRaw).toLowerCase() === 'on' || String(wsCompRaw) === '1';
  args.push('--ws-compression', wsCompOn ? 'on' : 'off');
  if (opts.onlineLimitFile) {
    args.push('--limit-file', String(opts.onlineLimitFile));
  }
  if (opts.ownerFile) {
    args.push('--owner-file', String(opts.ownerFile));
  }
  if (opts.identityKeyFile) {
    args.push('--identity-key-file', String(opts.identityKeyFile));
  }
  if (opts.resultKeyFile) {
    args.push('--result-key-file', String(opts.resultKeyFile));
  }
  if (opts.packsDir) {
    args.push('--packs-dir', String(opts.packsDir));
  }
  if (Number.isFinite(opts.ratePerSec) && opts.ratePerSec > 0) {
    args.push('--rate-per-sec', String(Math.round(opts.ratePerSec)));
  }
  if (Number.isFinite(opts.rateBurst) && opts.rateBurst > 0) {
    args.push('--rate-burst', String(Math.round(opts.rateBurst)));
  }
  if (Number.isFinite(opts.heavyPerSec) && opts.heavyPerSec > 0) {
    args.push('--heavy-per-sec', String(Math.round(opts.heavyPerSec)));
  }
  if (Number.isFinite(opts.heavyBurst) && opts.heavyBurst > 0) {
    args.push('--heavy-burst', String(Math.round(opts.heavyBurst)));
  }
  const timerScale = opts.timerScale ?? opts.matchHost?.matchOptions?.timerScale;
  if (Number.isFinite(timerScale) && timerScale > 0 && timerScale <= 10) {
    args.push('--timer-scale', String(timerScale));
  }

  const child = spawn(cBin, args, {
    cwd: ENGINE_ROOT,
    stdio: ['ignore', 'pipe', 'pipe'],
    env: { ...process.env },
  });

  let stderrBuf = '';
  child.stderr.on('data', (d) => { stderrBuf += d.toString(); });

  const url = `http://${host}:${port}`;
  let exited = false;
  child.once('exit', () => { exited = true; });

  let health = null;
  try {
    health = await waitHealth(url, 12000);
  } catch (err) {
    if (!exited) child.kill('SIGKILL');
    throw new Error(`${err.message}\nstderr:\n${stderrBuf.slice(-1200)}`);
  }

  // Fetch vanilla /cs/ index and version metadata for test assertions that read srv.content / srv.versions
  const vanillaCs = health?.content?.vanilla || null;
  let vanillaIndex = null;
  if (vanillaCs) {
    try {
      const ir = await fetch(`${url}/cs/${vanillaCs.slice(0, 16)}/index.json`);
      if (ir.ok) vanillaIndex = await ir.json();
    } catch {}
  }

  const verInfo = health?.versions || null;
  // Only probe welcome.versions when opts.versions was explicitly supplied (keeps reconnect.hello.fresh == 0 otherwise)
  let versionCsMap = new Map();
  if (vanillaCs) versionCsMap.set('act2autochess', vanillaCs);
  if (opts.versions && verInfo && Array.isArray(verInfo.enabled) && verInfo.enabled.length > 1) {
    try {
      const ws = new WebSocket(`ws://${host}:${port}/ws`);
      await new Promise((resolve) => {
        const timer = setTimeout(() => { try { ws.close(); } catch {} resolve(); }, 2000);
        ws.addEventListener('open', () => ws.send(JSON.stringify({ t: 'hello', name: '_shim_probe' })));
        ws.addEventListener('message', (ev) => {
          try {
            const msg = JSON.parse(String(ev.data));
            if (msg.t === 'welcome' && Array.isArray(msg.versions)) {
              for (const v of msg.versions) versionCsMap.set(v.id, v.cs);
              clearTimeout(timer);
              try { ws.close(); } catch {}
              resolve();
            }
          } catch {}
        });
        ws.addEventListener('error', () => { clearTimeout(timer); resolve(); });
      });
    } catch {}
  }

  const versionsProxy = {
    ids: verInfo ? [...verInfo.enabled] : ['act2autochess'],
    defaultId: verInfo ? verInfo.default : 'act2autochess',
    nonDefault: verInfo ? verInfo.enabled.filter((id) => id !== 'act2autochess') : [],
    isEnabled: (id) => (verInfo ? verInfo.enabled.includes(id) : id === 'act2autochess'),
    csOf: (id) => versionCsMap.get(id) ?? null,
  };

  const versionHostsProxy = verInfo
    ? { stats: () => ({ ...(verInfo.hosts || { workers: 0, matches: 0, transport: 'process' }) }) }
    : null;

  let closing = null;
  async function close() {
    if (closing) return closing;
    closing = (async () => {
      if (exited) return;
      await new Promise((resolve) => {
        const timer = setTimeout(() => {
          try { child.kill('SIGKILL'); } catch {}
          resolve();
        }, 2500);
        child.once('exit', () => { clearTimeout(timer); resolve(); });
        try { child.kill('SIGTERM'); } catch { clearTimeout(timer); resolve(); }
      });
    })();
    return closing;
  }

  return {
    port,
    host,
    url,
    wsUrl: `ws://${host}:${port}/ws`,
    content: vanillaCs ? { cs: vanillaCs, index: vanillaIndex } : null,
    versions: versionsProxy,
    versionHosts: versionHostsProxy,
    close,
    _cChild: child,
  };
}
