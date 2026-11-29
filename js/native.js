// js/native.js — Loads the zero-dependency N-API native addon (build/stronghold_engine.node)
import { createRequire } from 'node:module';
import { existsSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { dirname, resolve } from 'node:path';

const __dirname = dirname(fileURLToPath(import.meta.url));
const DEFAULT_ADDON_PATH = resolve(__dirname, '../build/stronghold_engine.node');

let cached = undefined;
let loadErr = null;

export function loadNative(addonPath = DEFAULT_ADDON_PATH) {
  if (cached !== undefined && addonPath === DEFAULT_ADDON_PATH) return cached;
  try {
    if (!existsSync(addonPath)) {
      loadErr = new Error(`Native addon not built: ${addonPath} (run 'make all')`);
      if (addonPath === DEFAULT_ADDON_PATH) cached = null;
      return null;
    }
    const req = createRequire(import.meta.url);
    const mod = req(addonPath);
    if (addonPath === DEFAULT_ADDON_PATH) cached = mod;
    return mod;
  } catch (err) {
    loadErr = err;
    if (addonPath === DEFAULT_ADDON_PATH) cached = null;
    return null;
  }
}

export function nativeAvailable() {
  return loadNative() !== null;
}

export function nativeLoadError() {
  return loadErr;
}
