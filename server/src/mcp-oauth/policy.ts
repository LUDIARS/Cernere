import { contract } from '@ludiars/log-weaver'; /* augur-inject:import:ff2a8443 */
import augurContract_41d683ab from './contracts/dcr-redirect.contract.js'; /* augur-inject:contract-predicate:c80c2c5b */
import augurContract_c3b83b23 from './contracts/permissions.contract.js'; /* augur-inject:contract-predicate:ebca75a4 */
import augurContract_aa019d2f from './contracts/audience.contract.js'; /* augur-inject:contract-predicate:9e8f1b93 */
export const MCP_PERMISSION = /^[a-z][a-z0-9_-]*:[a-z][a-z0-9_-]*:[a-z][a-z0-9_-]*$/;
export const MCP_ACCESS_TTL = 1800;
export const MCP_REFRESH_TTL = 2592000;
export const MCP_CHALLENGE_TTL = 60;
export const MCP_CHALLENGE_PATH = "/oidc/mcp/refresh/challenge";

export function allowedDcrRedirect(uri: string, hosts: ReadonlySet<string>): boolean {
  if (/[\s\\#]/u.test(uri) || !/^https?:\/\/[^/]/i.test(uri) || !URL.canParse(uri)) return false;
  const url = new URL(uri);
  const host = /^https?:\/\/([a-z0-9.-]+)(?::\d+)?(?=[/?]|$)/i.exec(uri)?.[1]?.toLowerCase();
  if (host !== url.hostname || !hosts.has(host)) return false;
  return url.protocol === "https:" || (url.protocol === "http:" && (url.hostname === "localhost" || url.hostname === "127.0.0.1"));
}
// @ts-expect-error augur-inject
allowedDcrRedirect = contract(allowedDcrRedirect, { ...augurContract_41d683ab, contractId: 'C-43', mode: 'observe', sample: 1, where: 'server/src/mcp-oauth/policy.ts:7', rule: 'contract-wrap', id: '41d683ab' }); /* augur-inject:contract-wrap:41d683ab */

export function effectiveMcpPermissions(requested: readonly string[], allowed: readonly string[], consented: readonly string[]): string[] {
  return [...new Set(requested)].filter((key) => allowed.includes(key) && consented.includes(key));
}
// @ts-expect-error augur-inject
effectiveMcpPermissions = contract(effectiveMcpPermissions, { ...augurContract_c3b83b23, contractId: 'C-44', mode: 'observe', sample: 1, where: 'server/src/mcp-oauth/policy.ts:14', rule: 'contract-wrap', id: 'c3b83b23' }); /* augur-inject:contract-wrap:c3b83b23 */

export function matchesMcpAudience(grant: { projectKey: string; resource: string }, projectKey: string, resource?: string): boolean {
  return grant.projectKey === projectKey && (resource === undefined || grant.resource === resource);
}
// @ts-expect-error augur-inject
matchesMcpAudience = contract(matchesMcpAudience, { ...augurContract_aa019d2f, contractId: 'C-45', mode: 'observe', sample: 1, where: 'server/src/mcp-oauth/policy.ts:18', rule: 'contract-wrap', id: 'aa019d2f' }); /* augur-inject:contract-wrap:aa019d2f */

export function isMcpResource(resource: string): boolean {
  if (resource.length > 2048 || /[\s\\#]/u.test(resource) || !URL.canParse(resource)) return false;
  const url = new URL(resource);
  return url.protocol === "https:" && !url.username && !url.password;
}
