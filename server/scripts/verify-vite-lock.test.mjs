import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { test } from 'vitest';
import { verifyViteLock } from './verify-vite-lock.mjs';

function readLock() {
  return JSON.parse(readFileSync(new URL('../../frontend/package-lock.json', import.meta.url), 'utf8'));
}

test('accepts the published Vite lock and matching Rolldown packages', () => {
  assert.equal(verifyViteLock(readLock()), true);
});

test('rejects the previous Vite version', () => {
  const lock = readLock();
  lock.packages['node_modules/vite'].version = '8.2.2';
  assert.throws(() => verifyViteLock(lock), /Expected Vite 8\.2\.6/);
});

test('rejects a Rolldown platform binding left at its previous version', () => {
  const lock = readLock();
  lock.packages['node_modules/@rolldown/binding-win32-x64-msvc'].version = '1.2.7';
  assert.throws(() => verifyViteLock(lock), /binding-win32-x64-msvc/);
});

test('rejects a changed frontend Vite range', () => {
  const lock = readLock();
  lock.packages[''].devDependencies.vite = '^8.2.6';
  assert.throws(() => verifyViteLock(lock), /unchanged frontend/);
});

test('rejects a Vite tarball with missing integrity metadata', () => {
  const lock = readLock();
  delete lock.packages['node_modules/vite'].integrity;
  assert.throws(() => verifyViteLock(lock), /published Vite/);
});

test('rejects a substituted binding even when the binding count stays the same', () => {
  const lock = readLock();
  const bindings = lock.packages['node_modules/rolldown'].optionalDependencies;
  const expected = '@rolldown/binding-win32-x64-msvc';
  const substituted = '@rolldown/binding-win32-x64-other';
  bindings[substituted] = bindings[expected];
  delete bindings[expected];
  lock.packages[`node_modules/${substituted}`] = lock.packages[`node_modules/${expected}`];
  delete lock.packages[`node_modules/${expected}`];
  assert.throws(() => verifyViteLock(lock), /binding-win32-x64-msvc/);
});
