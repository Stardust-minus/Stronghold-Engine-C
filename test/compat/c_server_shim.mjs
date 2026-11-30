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
  parseRange,
  acceptsGzip,
  pickEncoding,
  parseTrustProxy,
  computeBuildTag,
  buildTag,
  resetBuildTag,
  BUILD_INPUTS,
  ROOT,
  createStaticHandler,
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
      if (r.ok) return;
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

  try {
    await waitHealth(url, 12000);
  } catch (err) {
    if (!exited) child.kill('SIGKILL');
    throw new Error(`${err.message}\nstderr:\n${stderrBuf.slice(-1200)}`);
  }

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
    close,
    _cChild: child,
  };
}
