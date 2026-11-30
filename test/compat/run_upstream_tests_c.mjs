#!/usr/bin/env node
// Runs upstream JS HTTP/WS/Lobby/Browser E2E test suites directly against the pure-C23
// `stronghold_server` binary via `c_server_loader.mjs`, producing a structured summary of
// passed/failed files and failing test cases.
//
// Usage:
//   SP_UPSTREAM_DIR=/path/to/main-repo node test/compat/run_upstream_tests_c.mjs [file1 file2 ...]

import { spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const ENGINE_ROOT = path.resolve(__dirname, '../..');
const UPSTREAM_DIR = process.env.SP_UPSTREAM_DIR || '';
const C_BIN = process.env.C_BIN || path.join(ENGINE_ROOT, 'build/stronghold_server');
const LOADER = path.join(__dirname, 'c_server_loader.mjs');

if (!UPSTREAM_DIR || !fs.existsSync(path.join(UPSTREAM_DIR, 'server/index.js'))) {
  console.error('ERROR: Set SP_UPSTREAM_DIR to the main project root');
  process.exit(2);
}
if (!fs.existsSync(C_BIN)) {
  console.error(`ERROR: C23 server binary not found: ${C_BIN}`);
  process.exit(2);
}

const VERIFIED_WS_SUITE = [
  'test/lobby-kick.test.js',
  'test/lobby-bot-band.test.js',
  'test/lobby-spectate-switch.test.js',
];

const VERIFIED_E2E_SUITE = [
  'test/ui/band-draft-free.e2e.test.js',
  'test/ui/band-draft-skip.e2e.test.js',
  'test/ui/facing.e2e.test.js',
  'test/ui/emotes.e2e.test.js',
  'test/ui/room-list.e2e.test.js',
  'test/ui/spectator-roster.e2e.test.js',
  'test/ui/refresh-tap.e2e.test.js',
  'test/ui/modal.e2e.test.js',
  'test/ui/settings-storage.e2e.test.js',
];

const argv = process.argv.slice(2);
const wantE2E = argv.includes('--e2e');
const explicitFiles = argv.filter((a) => !a.startsWith('--'));
const files = explicitFiles.length > 0
  ? explicitFiles
  : (wantE2E ? [...VERIFIED_WS_SUITE, ...VERIFIED_E2E_SUITE] : VERIFIED_WS_SUITE);
const TIMEOUT_MS = Number(process.env.TEST_TIMEOUT_MS || (wantE2E ? 90000 : 45000));
if (wantE2E && !process.env.SP_E2E) process.env.SP_E2E = '1';
if (wantE2E && !process.env.CHROME_PATH) {
  for (const cand of ['/usr/bin/google-chrome', '/usr/bin/google-chrome-stable', '/usr/bin/chromium', '/usr/bin/chromium-browser']) {
    if (fs.existsSync(cand)) { process.env.CHROME_PATH = cand; break; }
  }
}

async function runOne(relPath) {
  const abs = path.isAbsolute(relPath) ? relPath : path.join(UPSTREAM_DIR, relPath);
  if (!fs.existsSync(abs)) {
    return { file: relPath, ok: false, pass: 0, fail: 1, reason: 'FILE_NOT_FOUND', tail: '' };
  }
  return new Promise((resolve) => {
    const t0 = Date.now();
    const child = spawn(
      process.execPath,
      ['--import', LOADER, '--test', abs],
      {
        cwd: UPSTREAM_DIR,
        env: { ...process.env, C_BIN, SP_UPSTREAM_DIR: UPSTREAM_DIR, NO_OPEN: '1' },
        stdio: ['ignore', 'pipe', 'pipe'],
      }
    );
    let out = '';
    child.stdout.on('data', (d) => { out += d.toString(); });
    child.stderr.on('data', (d) => { out += d.toString(); });
    const timer = setTimeout(() => {
      try { child.kill('SIGKILL'); } catch {}
    }, TIMEOUT_MS);
    child.once('exit', (code, sig) => {
      clearTimeout(timer);
      const ms = Date.now() - t0;
      const pm = out.match(/(?:#|ℹ) pass (\d+)/);
      const fm = out.match(/(?:#|ℹ) fail (\d+)/);
      const sm = out.match(/(?:#|ℹ) skipped (\d+)/);
      const pass = pm ? Number(pm[1]) : 0;
      const fail = fm ? Number(fm[1]) : (code === 0 ? 0 : 1);
      const skipped = sm ? Number(sm[1]) : 0;
      const ok = code === 0 && fail === 0;
      const failLines = out
        .split('\n')
        .filter((l) => /not ok |✖ |AssertionError|ERR_|Error:|actual:|expected:/.test(l))
        .slice(0, 6)
        .join('\n');
      resolve({ file: relPath, ok, pass, fail, skipped, ms, sig, tail: failLines || out.slice(-400) });
    });
  });
}

let filesPass = 0, filesFail = 0, totalPass = 0, totalFail = 0;
for (const f of files) {
  const r = await runOne(f);
  totalPass += r.pass;
  totalFail += r.fail;
  if (r.ok) {
    filesPass++;
    console.log(`[PASS] ${r.file} (${r.pass} pass${r.skipped ? `, ${r.skipped} skip` : ''}, ${r.ms}ms)`);
  } else {
    filesFail++;
    console.log(`[FAIL] ${r.file} (${r.pass} pass, ${r.fail} fail${r.skipped ? `, ${r.skipped} skip` : ''}, ${r.ms}ms${r.sig ? ' ' + r.sig : ''})`);
    if (r.tail) {
      for (const line of r.tail.split('\n').slice(0, 6)) console.log(`       ${line}`);
    }
  }
}

console.log('\n========================================');
console.log(`UPSTREAM-ON-C23 COMPAT SUMMARY: ${filesPass}/${files.length} files passed | ${totalPass} tests passed, ${totalFail} failed`);
console.log('========================================');
if (filesFail > 0) process.exitCode = 1;
