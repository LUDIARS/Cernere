import { readFileSync } from 'node:fs';
import { pathToFileURL } from 'node:url';
import { contract } from '@ludiars/log-weaver'; /* augur-inject:import:6b3f393c */
import augurContract_61341a02 from './vite-lock.contract.mjs'; /* augur-inject:contract-predicate:bba058d9 */
import { viteLockError } from './vite-lock.contract.mjs';

export function verifyViteLock(lock) {
  const error = viteLockError(lock);
  if (error !== null) throw new Error(error);
  return true;
}
// @ts-expect-error augur-inject
verifyViteLock = contract(verifyViteLock, { ...augurContract_61341a02, contractId: 'C-42', mode: 'observe', sample: 1, where: 'server/scripts/verify-vite-lock.mjs:7', rule: 'contract-wrap', id: '61341a02' }); /* augur-inject:contract-wrap:61341a02 */

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  verifyViteLock(JSON.parse(readFileSync(new URL('../../frontend/package-lock.json', import.meta.url), 'utf8')));
}
