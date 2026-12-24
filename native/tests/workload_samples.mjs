// workload の権限の Node 版の値。server の実装をそのまま動かす (DB には触れない部分だけ)。
//   NODE_PATH=<zod 4.5.4 を入れた node_modules> node native/tests/workload_samples.mjs > native/tests/workload_samples.hpp
import crypto from "node:crypto";
import { createRequire } from "node:module";
import { AppError, load, outcome, print } from "./node_reference.mjs";

const { z } = createRequire(process.env.NODE_PATH + "/")("zod");
globalThis.deps = { z, AppError, placeIdSchema: z.string(), crypto, createPublicKey: crypto.createPublicKey, contract: (run) => run,
  registrationContract: {}, grantContract: {}, claimsContract: {}, listenerConfigContract: {} };
const kiosk = await load("auth/onsite-kiosk-input.ts", "z, AppError, createPublicKey, placeIdSchema");
globalThis.deps.normalizeEd25519PublicKeyPem = kiosk.normalizeEd25519PublicKeyPem;
const input = await load("workload/input.ts", "z, AppError, contract, registrationContract, grantContract, normalizeEd25519PublicKeyPem");
const { workloadClaims } = await load("workload/claims.ts", "contract, claimsContract");
const { workloadListenerConfig } = await load("http/workload-listener-config.ts", "contract, listenerConfigContract");

// RFC 8032 の公開の試験値。
const pem = "-----BEGIN PUBLIC KEY-----\nMCowBQYDK2VwAyEA11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo=\n-----END PUBLIC KEY-----\n";
const ec = crypto.generateKeyPairSync("ec", { namedCurve: "P-256" }).publicKey.export({ format: "pem", type: "spki" });
const base = { id: "site-a/excubitor", publicKeyPem: pem };
const registrations = [];
for (const payload of [base, null, [], {}, { id: base.id }, { ...base, extra: 1 }, { ...base, id: "excubitor" }, { ...base, id: "Site/x" }, { ...base, id: "a/b/c" }, { ...base, id: "a/" }, { ...base, id: "-a/b" }, { ...base, id: "a._-/b._-" }, { ...base, id: "a/" + "b".repeat(126) },
  { ...base, id: "a/" + "b".repeat(127) }, { ...base, id: 5 }, { ...base, publicKeyPem: pem.trim() }, { ...base, publicKeyPem: pem.replaceAll("\n", "\r\n") }, { ...base, publicKeyPem: pem + " \n\t" }, { ...base, publicKeyPem: " " + pem }, { ...base, publicKeyPem: pem.replaceAll("PUBLIC", "PRIVATE") },
  { ...base, publicKeyPem: pem.replace("MCow", "MC-w") }, { ...base, publicKeyPem: pem.replace("\nMCow", "MCow") }, { ...base, publicKeyPem: pem.replace("=\n", "=") }, { ...base, publicKeyPem: pem + pem }, { ...base, publicKeyPem: "not-a-key" }, { ...base, publicKeyPem: ec },
  { ...base, publicKeyPem: pem.replace("MCow", "MCox") }, { ...base, publicKeyPem: pem + " ".repeat(4096) }]) registrations.push({ payload, ...await outcome(() => input.parseWorkloadRegistration(payload)) });

const g = { subject: "site-a/excubitor", audience: "site-b/excubitor", action: "vault", resource: "service:concordia" };
const keys = ["KEY_A"], many = (n) => Array.from({ length: n }, (_, i) => `KEY_${i}`);
const act = (action, resource, extra = {}) => ({ ...g, action, resource, ...extra });
const grants = [];
for (const payload of [{ ...g, keys: ["KEY_B", "KEY_A", "KEY_A", "_x", "b"] }, g, { ...g, keys: [] }, { ...g, keys: null }, { ...g, keys: "KEY_A" }, { ...g, keys: ["*"] }, { ...g, keys: ["KEY A"] }, { ...g, keys: ["1KEY"] }, { ...g, keys: ["K".repeat(128)] }, { ...g, keys: ["K".repeat(129)] }, { ...g, keys: [5] },
  { ...g, keys: many(500) }, { ...g, keys: many(501) }, { ...g, keys, extra: 1 }, { ...g, keys, subject: "x" }, { ...g, keys, audience: "x" }, { ...g, keys, resource: "service:a/b" }, { ...g, keys, resource: "service:" }, { ...g, keys, resource: "service:" + "a".repeat(248) }, { ...g, keys, resource: "service:" + "a".repeat(249) },
  act("monitor", "node:site-b/excubitor"), act("monitor", "node:site-c/excubitor"), act("monitor", "node:site-b/excubitor", { keys }), ...["update", "restart", "deploy", "reflect", "start", "stop", "bootstrap", "data-export", "data-import", "spawn", ""].map((name) => act("operation:" + name, "service:x")),
  act("operation:restart", "service:*"), act("operation:restart", "service:a:b"), act("operation:restart", "service:a b"), act("operation:restart", "service:.a"), act("operation:restart", "service:a", { keys }), act("hq-config", "service:concordia"), act("hq-config", "service:other"), act("ai-spawn", "thread:123:456"),
  act("ai-inject", "thread:123:456"), act("ai-spawn", "thread:*:1"), act("ai-spawn", "thread:1:2:3"), act("ai-spawn", "thread:" + "1".repeat(21) + ":1"), act("ai-spawn", "thread:1:2", { keys }), act("bundle", "repository:LUDIARS/Cernere"), act("bundle", "repository:LUDIARS/*"), act("bundle", "repository:LUDIARS/Cernere/x"),
  act("", "service:x"), act("bundle", ""), act("other", "service:x")]) grants.push({ payload, ...await outcome(() => input.parseWorkloadGrant(payload)) });

const uuid = (n) => `10000000-0000-4000-8000-00000000000${n}`;
const credentials = { client_id: uuid(1), client_secret: "s".repeat(43), audience: g.audience };
const issue = { ...credentials, action: "vault", resource: g.resource }, check = { ...credentials, token: "wk1." + "a".repeat(43) };
const requests = [];
for (const [kind, schema, good, patches] of [["token", input.issueInput, issue, [{}, { keys: ["OTHER"] }, { sub: "x/y" }, { client_id: "x" }, { client_id: "10000000-0000-0000-8000-000000000001" }, { client_secret: "s".repeat(31) }, { client_secret: "s".repeat(32) }, { client_secret: "s".repeat(72) }, { client_secret: "s".repeat(73) },
  { audience: "x" }, { action: "" }, { action: "a".repeat(129) }, { resource: "" }, { resource: "r".repeat(257) }, { resource: undefined }]], ["introspect", input.introspectInput, check, [{}, { action: "vault" }, { token: "" }, { token: "t".repeat(8192) }, { token: "t".repeat(8193) }, { token: null }, { audience: 1 }]]]) {
  for (const patch of patches) { const payload = { ...good, ...patch }; requests.push({ kind, payload, ok: schema.safeParse(payload).success }); }
}

const NOW = Date.parse("2026-10-07T00:00:00.000Z");
const snapshot = () => ({
  subject: { id: g.subject, clientId: uuid(1), clientSecretHash: "a", revokedAt: null }, target: { id: g.audience, clientId: uuid(2), clientSecretHash: "b", revokedAt: null },
  key: { id: uuid(3), subject: g.subject, publicKeyPem: pem, revokedAt: null }, targetKey: { id: uuid(4), subject: g.audience, publicKeyPem: pem, revokedAt: null },
  grant: { id: uuid(5), subject: g.subject, audience: g.audience, action: "vault", resource: g.resource, keys: ["KEY_A", "KEY_B"], revokedAt: null },
  token: { id: uuid(6), tokenHash: "h", subject: g.subject, audience: g.audience, keyId: uuid(3), grantId: uuid(5), issuedAt: new Date(NOW), expiresAt: new Date(NOW + 60000), revokedAt: null } });
const claims = [];
for (const [name, change, now = NOW] of [["正常", () => {}], ...["subject", "target", "key", "targetKey", "grant", "token"].map((row) => [row + " の失効", (s) => { s[row].revokedAt = new Date(NOW); }]), ["発行の前", () => {}, NOW - 1], ["期限の 1 ms 前", () => {}, NOW + 59999], ["期限ちょうど", () => {}, NOW + 60000],
  ["60 秒を超える期限", (s) => { s.token.expiresAt = new Date(NOW + 60001); }], ["期限が発行以前", (s) => { s.token.issuedAt = new Date(NOW - 1); s.token.expiresAt = new Date(NOW - 1); }], ...[["token", "subject"], ["token", "audience"], ["token", "keyId"], ["key", "subject"], ["targetKey", "subject"], ["token", "grantId"], ["grant", "subject"], ["grant", "audience"]]
    .map(([row, field]) => [`${row}.${field} の食い違い`, (s) => { s[row][field] = "other/x"; }]), ["vault の keys なし", (s) => { s.grant.keys = null; }], ["vault の keys が空", (s) => { s.grant.keys = []; }], ["vault 以外", (s) => { s.grant.action = "monitor"; s.grant.keys = null; }]]) {
  const state = snapshot();
  change(state);
  claims.push({ name, now, state, value: workloadClaims(state, now) });
}

const full = { CERNERE_TLS_CERT_FILE: "cert.pem", CERNERE_TLS_KEY_FILE: " key.pem ", CERNERE_WORKLOAD_TLS_PORT: "8443" };
const listeners = [];
for (const env of [{}, full, ...Object.keys(full).map((key) => Object.fromEntries(Object.entries(full).filter(([k]) => k !== key))), { CERNERE_WORKLOAD_TLS_PORT: "8443" }, { ...full, CERNERE_TLS_CERT_FILE: " " }, ...["0", "65535", "65536", "abc", "84.43", "-1", "008443", "8080", "123456"].map((port) => ({ ...full, CERNERE_WORKLOAD_TLS_PORT: port }))]) {
  listeners.push({ env, ...await outcome(() => workloadListenerConfig(env, 8080)) });
}
print("workload_samples", "workload_samples.mjs", "workload-authority", { registrations, grants, requests, claims, listeners });
