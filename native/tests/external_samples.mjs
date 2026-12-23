// 外部の本人確認 (OAuth 連携・Google の ID token・Cloudflare Access の assertion) の Node 版の値。
// server の実装をそのまま動かす。通信・DB・Redis・時計だけを差し替え、署名は jsonwebtoken 9.0.3、入力の検査は zod (どちらも server の lock と同じ版)。
//   NODE_PATH=<jsonwebtoken と zod を入れた node_modules> node native/tests/external_samples.mjs > native/tests/external_samples.hpp
// RSA の秘密鍵は書き出さない。
import crypto from "node:crypto";
import { readFileSync } from "node:fs";
import { createRequire, stripTypeScriptTypes } from "node:module";

const jwt = createRequire(process.env.NODE_PATH + "/")("jsonwebtoken");
const { generateKeyPairSync, createPublicKey, createHash } = crypto;

class AppError extends Error {
  constructor(status, message) { super(message); this.status = status; }
  static badRequest(m) { return new AppError(400, m); }
  static unauthorized(m) { return new AppError(401, m); }
  static forbidden(m) { return new AppError(403, m); }
  static serviceUnavailable(m) { return new AppError(503, m); }
}
globalThis.deps = { jwt, AppError, createPublicKey, createHash };
/** server の 1 ファイルを、import を deps の値に置き換えて読み込む。 */
async function load(path, names, tail = "") {
  const code = readFileSync(new URL("../../server/src/" + path, import.meta.url), "utf8")
    .replace(/^import [\s\S]*?from "[^"]+";$/gm, "");
  return import("data:text/javascript;base64," + Buffer.from(
    `const { ${names} } = globalThis.deps;\n` + stripTypeScriptTypes(code, { mode: "transform" }) + tail).toString("base64"));
}

const NOW = 1_800_000_000_000;
const seconds = NOW / 1000;
const pair = generateKeyPairSync("rsa", { modulusLength: 2048 });
const other = generateKeyPairSync("rsa", { modulusLength: 2048 });
const weak = generateKeyPairSync("rsa", { modulusLength: 1024 });
const jwk = (key, extra) => ({ ...key.publicKey.export({ format: "jwk" }), ...extra });
const without = (object, ...keys) => Object.fromEntries(Object.entries(object).filter(([k]) => !keys.includes(k)));
const sign = (payload, { key = pair.privateKey, kid = "kid-1", algorithm = "RS256" } = {}) =>
  jwt.sign(payload, algorithm === "none" ? "" : algorithm === "HS256" ? "shared-secret" : key, { algorithm, ...(kid === null ? {} : { keyid: kid }) });
const reply = (body, headers = {}, ok = true) => ({ ok, status: ok ? 200 : 500, headers: new Headers(headers), json: async () => {
  if (typeof body === "string") return JSON.parse(body);
  return body;
} });
const outcome = async (run) => {
  try { return { value: await run() }; }
  catch (e) { return { status: e.status ?? null, error: e.reason ?? e.message }; }
};

// ── Google ──
const { GoogleSigningKeys } = await load("auth/google-signing-keys.ts", "AppError, createPublicKey");
globalThis.deps.GoogleSigningKeys = GoogleSigningKeys;
const { verifyGoogleIdToken } = await load("auth/google-id-token.ts", "AppError, jwt, GoogleSigningKeys");
const googleJwk = jwk(pair, { kid: "kid-1", alg: "RS256", use: "sig" });
const g = { iss: "https://accounts.google.com", aud: "client", sub: "google-1", email: "a@example.com", email_verified: true, nonce: "nonce-1",
  iat: seconds - 10, exp: seconds + 3600, name: " 山田 太郎 ", picture: "https://lh3.example/p.png" };
const expected = { clientId: "client", nonce: "nonce-1", hostedDomains: [] };
const googleCases = [
  ["正常", g], ["https なしの iss", { ...g, iss: "accounts.google.com" }], ["別の iss", { ...g, iss: "https://evil.example" }],
  ["別の aud", { ...g, aud: "other" }], ["aud の配列 1 件", { ...g, aud: ["client"] }], ["aud が複数で azp なし", { ...g, aud: ["client", "x"] }],
  ["aud が複数で azp が自分", { ...g, aud: ["client", "x"], azp: "client" }], ["別の azp", { ...g, azp: "x" }], ["別の nonce", { ...g, nonce: "n" }],
  ["nonce なし", without(g, "nonce")], ["期限切れ 59 秒", { ...g, iat: seconds - 3600, exp: seconds - 59 }], ["期限切れ 60 秒", { ...g, iat: seconds - 3600, exp: seconds - 60 }],
  ["iat が 60 秒先", { ...g, iat: seconds + 60 }], ["iat が 61 秒先", { ...g, iat: seconds + 61 }], ["exp が iat 以前", { ...g, iat: seconds + 5, exp: seconds + 5 }],
  ["nbf が先", { ...g, nbf: seconds + 61 }], ["未確認のメール", { ...g, email_verified: false }], ["確認済みが文字列", { ...g, email_verified: "true" }],
  ["メールなし", without(g, "email")], ["メールの形", { ...g, email: "a@example" }], ["メールの空白", { ...g, email: "a b@example.com" }],
  ["メールの長さ", { ...g, email: "a".repeat(243) + "@example.com" }], ["sub の空白", { ...g, sub: "a b" }], ["sub の長さ", { ...g, sub: "a".repeat(256) }],
  ["名前の空白だけ", { ...g, name: "  " }], ["名前の長さ", { ...g, name: "名".repeat(201) }], ["http の画像", { ...g, picture: "http://a.example/p" }],
  ["画像の大文字", { ...g, picture: "HTTPS://a.example/p" }],
  ["hd なし", g, { hostedDomains: ["example.com"] }], ["hd の大文字", { ...g, hd: "Example.com" }, { hostedDomains: ["example.com"] }],
  ["別の hd", { ...g, hd: "evil.example" }, { hostedDomains: ["example.com"] }],
  ["別の鍵の署名", g, {}, { key: other.privateKey }], ["知らない kid", g, {}, { kid: "kid-9" }], ["kid なし", g, {}, { kid: null }],
  ["HS256", g, {}, { algorithm: "HS256" }], ["署名なし", g, {}, { algorithm: "none" }], ["長い kid", g, {}, { kid: "k".repeat(201) }],
];
const google = [];
for (const [name, payload, patch = {}, signing = {}] of googleCases) {
  const keys = new GoogleSigningKeys(async () => reply({ keys: [googleJwk] }, { "cache-control": "max-age=3600" }), () => NOW);
  const token = sign(payload, signing), want = { ...expected, ...patch };
  google.push({ name, token, ...want, ...await outcome(async () => {
    const { sub, email, name: n = null, picture = null } = await verifyGoogleIdToken(token, want, keys, () => NOW);
    return { sub, email, name: n, picture };
  }) });
}

// ── 署名鍵の取得とキャッシュ ──
const wire = (r) => r === null ? null : { ok: r.ok, body: r.body, headers: r.headers };
/** steps: [経過 ms, kid, その時点の応答]。応答は、問い合わせたときだけ使われる。 */
async function replay(steps, get) {
  let now = 0, current = null, fetches = 0;
  const fetcher = async () => { fetches += 1; if (current === null) throw new Error("network"); return reply(current.body, current.headers, current.ok); };
  const out = [];
  for (const [at, kid, response, ...rest] of steps) {
    now = NOW + at; current = response;
    const result = await outcome(async () => await get(kid, () => now, fetcher, ...rest) !== null);
    out.push({ at, kid, response: wire(response), extra: rest[0] ?? null, fetches, ...result });
  }
  return out;
}
const jwks = (keys, headers = { "cache-control": "public, max-age=600" }, ok = true) => ({ ok, body: { keys }, headers });
const good = jwks([googleJwk]), two = jwks([googleJwk, { ...jwk(other, { kid: "kid-2", alg: "RS256", use: "sig" }) }]);
const googleSequences = [
  [[0, "kid-1", good], [599_999, "kid-1", null], [600_000, "kid-1", null], [600_001, "kid-1", good], [660_000, "kid-1", good]],
  [[0, "kid-1", good], [1000, "kid-2", two], [60_000, "kid-2", two], [60_001, "kid-2", null]],
  [[0, "kid-1", jwks([googleJwk], { "cache-control": "max-age=7200" })], [3_599_999, "kid-1", null], [3_600_000, "kid-1", null]],
  [[0, "kid-1", jwks([googleJwk], { "cache-control": "max-age=600", age: "590" })], [9_999, "kid-1", null], [10_000, "kid-1", null]],
  [[0, "kid-1", jwks([googleJwk], { "cache-control": "no-store, max-age=600" })], [1, "kid-1", null]],
  [[0, "kid-1", jwks([googleJwk], {})], [1, "kid-1", null]],
  ...[[], [googleJwk, googleJwk], [without(googleJwk, "alg")], [{ ...googleJwk, use: "enc" }], [{ ...googleJwk, kty: "EC" }], [without(googleJwk, "kid")],
    [jwk(weak, { kid: "kid-1", alg: "RS256", use: "sig" })], [googleJwk, null], Array.from({ length: 33 }, (_, i) => ({ ...googleJwk, kid: "kid-" + i }))]
    .map((keys) => [[0, "kid-1", jwks(keys)]]),
  [[0, "kid-1", jwks([googleJwk], {}, false)]], [[0, "kid-1", { ok: true, body: "<html>", headers: {} }]],
];
const googleKeys = [];
for (const steps of googleSequences) {
  let instance, clock = NOW, fetcher;
  instance = new GoogleSigningKeys((...a) => fetcher(...a), () => clock);
  googleKeys.push(await replay(steps, (kid, now, f) => { clock = now(); fetcher = f; return instance.get(kid); }));
}
const edgeJwks = await load("auth/edge-jwks.ts", "createPublicKey");
const TEAM = "example.cloudflareaccess.com";
const e1 = jwk(pair, { kid: "kid-1", use: "sig" }), e2 = jwk(other, { kid: "kid-2" });
const hour = 3_600_000;
const edgeSequences = [
  [[0, "kid-1", jwks([e1])], [6 * hour - 1, "kid-1", null], [6 * hour, "kid-1", null], [6 * hour + 1, "kid-1", null], [6 * hour + 60_000, "kid-1", jwks([e1])]],
  [[0, "kid-1", jwks([e1])], [6 * hour, "kid-1", null, false], [6 * hour + 1, "kid-1", null, false], [6 * hour + 2, "kid-1", null, true]],
  [[0, "kid-1", jwks([e1])], [1000, "kid-2", jwks([e1, e2])], [60_000, "kid-2", jwks([e1, e2])], [60_001, "kid-1", null]],
  [[0, "kid-1", null], [1, "kid-1", null], [2, "kid-1", jwks([e1])]],
  ...[[], [{ ...e1, use: "enc" }], [{ ...e1, kty: "EC" }], [without(e1, "kid")], [{ ...e1, n: 1 }, e2], [{ ...e2, kid: "kid-1", n: 1 }, e2]]
    .map((keys) => [[0, "kid-1", jwks(keys)], [1, "kid-2", jwks(keys)]]),
  [[0, "kid-1", { ok: true, body: {}, headers: {} }]], [[0, "kid-1", jwks([e1], {}, false)]],
];
const edgeKeys = [];
for (const steps of edgeSequences) {
  edgeJwks.resetEdgeJwksCache();
  edgeKeys.push(await replay(steps, (kid, now, f, stale = true) => edgeJwks.getEdgeSigningKey(TEAM, kid, now(), f, stale)));
}

// ── Cloudflare Access の assertion ──
Object.assign(globalThis.deps, { getEdgeSigningKey: edgeJwks.getEdgeSigningKey });
const edge = await load("auth/edge-assertion.ts", "jwt, createHash, getEdgeSigningKey");
const binding = { teamDomain: TEAM, audTags: ["aud-tag-1", "aud-tag-2"], subjectClaim: "sub", allowedEmailDomains: ["example.co.jp"] };
const a = { iss: `https://${TEAM}`, aud: ["aud-tag-1"], sub: "cf-user-1", email: " Taro@Example.co.jp", iat: seconds - 10, exp: seconds + 3600,
  identity_nonce: "nonce-1", custom: { sub: " google-sub-1 ", name: " 山田 太郎 " } };
const edgeCases = [
  ["正常", a], ["aud の文字列", { ...a, aud: "aud-tag-2" }], ["aud の大文字と空白", { ...a, aud: [" AUD-TAG-1 "] }], ["aud のどれか", { ...a, aud: ["x", "aud-tag-1"] }],
  ["別の aud", { ...a, aud: ["x"] }], ["aud なし", without(a, "aud")], ["別の iss", { ...a, iss: "https://evil.cloudflareaccess.com" }], ["iss なし", without(a, "iss")],
  ["iss と aud の両方", { ...a, iss: "x", aud: "x" }], ["期限切れ 59 秒", { ...a, exp: seconds - 59 }], ["期限切れ 60 秒", { ...a, exp: seconds - 60 }],
  ["exp なし", without(a, "exp")], ["nbf が 60 秒先", { ...a, nbf: seconds + 60 }], ["nbf が 61 秒先", { ...a, nbf: seconds + 61 }],
  ["サービストークン", { ...a, common_name: "ci.access", sub: "" }], ["common_name だけ", { ...a, common_name: "x" }], ["common_name の空白", { ...a, common_name: " " }],
  ["空の sub", { ...a, sub: " " }], ["sub なし", without(a, "sub")], ["メールなし", without(a, "email")],
  ["@ の前なし", { ...a, email: "@example.co.jp" }], ["@ の後なし", { ...a, email: "taro@" }], ["@ が 2 つ", { ...a, email: "taro@@example.co.jp" }],
  ["別の domain", { ...a, email: "a@gmail.com" }], ["似た domain", { ...a, email: "a@evil-example.co.jp" }], ["下の domain", { ...a, email: "a@sub.example.co.jp" }],
  ["custom なし", without(a, "custom", "identity_nonce")], ["custom の配列", { ...a, custom: ["x"] }], ["空の subject", { ...a, custom: { sub: " ", name: "" } }],
  ["subject の数", { ...a, custom: { sub: 1 } }], ["subject を使わない", a, { subjectClaim: null }],
  ["別の鍵の署名", a, {}, { key: other.privateKey }], ["知らない kid", a, {}, { kid: "kid-9" }], ["kid なし", a, {}, { kid: null }],
  ["HS256", a, {}, { algorithm: "HS256" }], ["署名なし", a, {}, { algorithm: "none" }],
];
const edgeAssertions = [];
for (const [name, payload, patch = {}, signing = {}] of edgeCases) {
  edgeJwks.resetEdgeJwksCache();
  const token = sign(payload, signing), b = { ...binding, ...patch };
  edgeAssertions.push({ name, token, binding: b, ...await outcome(() => edge.verifyEdgeAssertion(b, token, { now: NOW, fetchImpl: async () => reply({ keys: [e1] }) })) });
}
for (const token of ["not-a-jwt", " ", "a.b.c", "..", sign(a) + "x"]) {
  edgeJwks.resetEdgeJwksCache();
  edgeAssertions.push({ name: "壊れた形", token, binding, ...await outcome(() => edge.verifyEdgeAssertion(binding, token, { now: NOW, fetchImpl: async () => reply({ keys: [e1] }) })) });
}

// ── get-identity ──
const stored = new Map();
globalThis.deps.redis = { get: async (k) => stored.get(k) ?? null, set: async (k, v) => void stored.set(k, v) };
const { fetchEdgeIdentity } = await load("auth/edge-identity.ts", "redis");
const identities = [];
for (const raw of [
  { email: "Taro@example.co.jp", name: " 山田 ", user_uuid: "u-1", idp: { id: "x", type: "google" }, groups: [{ id: "g1", name: "Dev" }, { id: "g2" }, { name: "Ops" }, {}, null, "x", { id: 1, name: "n" }], amr: ["mfa", 1, "pwd"], extra: 1 },
  { name: "", idp: null, groups: "x", amr: null }, {}, { email: 1, name: 2, user_uuid: 3, idp: { type: 4 }, groups: [] }]) {
  stored.clear();
  const value = await fetchEdgeIdentity(TEAM, "nonce-1", "cookie", async () => reply(raw));
  identities.push({ raw, value, stored: Object.fromEntries(stored) });
}
const cookies = [];
for (const value of ["abc.DEF-_~", "a;b", "a b", "a,b", "a\"b", "a\\b", "a\nb", "é", "", "a=b&c%20"]) {
  let sent = null;
  await fetchEdgeIdentity(TEAM, null, value, async (url, init) => { sent = [url, init.headers.cookie]; return reply({}); });
  cookies.push({ value, sent });
}

// ── binding の入力 ──
const { parseInput } = await load("project/edge-bindings.ts", "AppError", "\nexport { parseInput };");
const input = { projectKey: " corp-hub ", teamDomain: " Example.cloudflareaccess.com ", audTags: [" AUD-1 ", ""], allowedEmailDomains: ["Example.co.jp"], provisioning: " auto " };
const inputs = [];
for (const payload of [input, { ...input, subjectClaim: " oid ", defaultRole: " Admin ", adminGroups: [""], fetchIdentity: false, requireDeviceCheck: true }, {},
  { ...input, projectKey: 1 }, without(input, "teamDomain"), ...["evil.example", "a.b.cloudflareaccess.com", "-a.cloudflareaccess.com", "a-.cloudflareaccess.com", "cloudflareaccess.com",
    "a.cloudflareaccess.com.evil.example", "a.cloudflareaccess.com/x"].map((teamDomain) => ({ ...input, teamDomain })),
  { ...input, audTags: "x" }, { ...input, audTags: [] }, { ...input, audTags: [{}] }, { ...input, allowedEmailDomains: [" "] }, without(input, "allowedEmailDomains"),
  { ...input, provisioning: "open" }, without(input, "provisioning"), { ...input, subjectClaim: null }, { ...input, subjectClaim: " " }, { ...input, defaultRole: "root" },
  { ...input, defaultRole: null }, { ...input, adminGroups: ["ops"] }, { ...input, adminGroups: null }, { ...input, fetchIdentity: "true" }, { ...input, requireDeviceCheck: 1 }]) {
  inputs.push({ payload, ...await outcome(() => parseInput(payload)) });
}

// ── 企業認証 ──
const { z } = createRequire(process.env.NODE_PATH + "/")("zod");
globalThis.deps.z = z;
const cloudflare = await load("enterprise/cloudflare-assertion.ts", "jwt, z, getEdgeSigningKey, AppError");
const uuid = (n) => `0000000${n}-0000-4000-8000-00000000000${n}`;
const connection = { teamDomain: TEAM, audience: "a".repeat(64), revision: uuid(1), requireMfa: true, maxAuthenticationAge: 3600 };
const facts = { amr: ["pop", "mfa"], auth_time: seconds - 100, cr_auth_revision: 3, cr_user_id: uuid(2), cr_connection_revision: uuid(1) };
const e = { iss: `https://${TEAM}`, aud: [connection.audience], sub: uuid(3), type: "app", iat: seconds - 10, exp: seconds + 600, custom: facts };
const custom = (patch, ...drop) => ({ ...e, custom: { ...without(facts, ...drop), ...patch } });
const enterprise = [];
for (const [name, payload, patch = {}, signing = {}] of [
  ["正常", e], ["空の common_name", { ...e, common_name: "" }], ["common_name", { ...e, common_name: "x" }], ["別の type", { ...e, type: "org" }], ["type なし", without(e, "type")],
  ["別の iss", { ...e, iss: "https://evil.cloudflareaccess.com" }], ["別の aud", { ...e, aud: "b".repeat(64) }], ["aud の大文字", { ...e, aud: "A".repeat(64) }],
  ["sub が UUID でない", { ...e, sub: "x" }], ["sub の版", { ...e, sub: "00000003-0000-9000-8000-000000000003" }], ["exp ちょうど", { ...e, exp: seconds }], ["exp が 1 秒先", { ...e, exp: seconds + 1 }],
  ["exp なし", without(e, "exp")], ["iat なし", { ...e, iat: undefined }, {}, { noIat: true }], ["iat が 60 秒先", { ...e, iat: seconds + 60 }], ["iat が 61 秒先", { ...e, iat: seconds + 61 }],
  ["iat が小数", { ...e, iat: seconds - 0.5 }], ["nbf が 1 秒先", { ...e, nbf: seconds + 1 }], ["custom なし", without(e, "custom")], ["custom の配列", { ...e, custom: [facts] }],
  ["amr なし", custom({}, "amr")], ["amr の空", custom({ amr: [] })], ["amr の文字列", custom({ amr: "mfa" })], ["amr の空文字", custom({ amr: ["mfa", ""] })], ["amr が 17 個", custom({ amr: Array(17).fill("mfa") })],
  ["amr の長さ", custom({ amr: ["mfa", "x".repeat(65)] })], ["mfa なし", custom({ amr: ["pwd"] })], ["mfa なしを許す接続", custom({ amr: ["pwd"] }), { requireMfa: false }],
  ["auth_time なし", custom({}, "auth_time")], ["auth_time の文字列", custom({ auth_time: String(seconds) })], ["auth_time が負", custom({ auth_time: -1 })],
  ["auth_time が 3600 秒前", custom({ auth_time: seconds - 3600 })], ["auth_time が 3601 秒前", custom({ auth_time: seconds - 3601 })],
  ["auth_time が iat の 60 秒後", custom({ auth_time: seconds + 50 })], ["auth_time が iat の 61 秒後", custom({ auth_time: seconds + 51 })],
  ["世代なし", custom({}, "cr_auth_revision")], ["世代の小数", custom({ cr_auth_revision: 1.5 })], ["別の接続の版", custom({ cr_connection_revision: uuid(4) })], ["接続の版なし", custom({}, "cr_connection_revision")],
  ["利用者なし", custom({}, "cr_user_id")], ["利用者が UUID でない", custom({ cr_user_id: "me" })],
  ["別の鍵の署名", e, {}, { key: other.privateKey }], ["知らない kid", e, {}, { kid: "kid-9" }], ["kid なし", e, {}, { kid: null }], ["HS256", e, {}, { algorithm: "HS256" }], ["署名なし", e, {}, { algorithm: "none" }]]) {
  edgeJwks.resetEdgeJwksCache();
  const token = signing.noIat ? jwt.sign(without(payload, "iat"), pair.privateKey, { algorithm: "RS256", keyid: "kid-1", noTimestamp: true }) : sign(payload, signing);
  const c = { ...connection, ...patch };
  enterprise.push({ name, token, connection: c, ...await outcome(() => cloudflare.verifyCloudflareAuthentication(c, token, { now: NOW, fetchImpl: async () => reply({ keys: [e1] }) })) });
}
for (const token of ["", "x", "a".repeat(16385)]) {
  enterprise.push({ name: "壊れた形", token, connection, ...await outcome(() => cloudflare.verifyCloudflareAuthentication(connection, token, { now: NOW, fetchImpl: async () => reply({ keys: [e1] }) })) });
}
const contract = await load("enterprise/connection-contract.ts", "z, AppError");
const settings = { projectKey: "corp-hub", organizationId: uuid(5), oidcClientId: "oidc-hub", teamDomain: TEAM, audience: "a".repeat(64), requireMfa: true, maxAuthenticationAge: 3600,
  maxSessionSeconds: 600, isActive: false, expectedRevision: null };
const connectionInputs = [];
for (const payload of [settings, { ...settings, extra: 1 }, ...Object.keys(settings).map((key) => without(settings, key)), { ...settings, projectKey: "" }, { ...settings, projectKey: "x".repeat(129) },
  { ...settings, organizationId: "x" }, { ...settings, teamDomain: "Example.cloudflareaccess.com" }, { ...settings, teamDomain: "evil.example" }, { ...settings, audience: "A".repeat(64) }, { ...settings, audience: "a".repeat(63) },
  { ...settings, requireMfa: "true" }, { ...settings, maxAuthenticationAge: 59 }, { ...settings, maxAuthenticationAge: 60 }, { ...settings, maxAuthenticationAge: 86400 }, { ...settings, maxAuthenticationAge: 86401 },
  { ...settings, maxSessionSeconds: 60.5 }, { ...settings, maxSessionSeconds: "600" }, { ...settings, expectedRevision: "x" }, { ...settings, expectedRevision: uuid(6) }]) {
  connectionInputs.push({ payload, ...await outcome(() => contract.parseConnection(payload)) });
}
const identityInputs = [];
const mapping = { projectKey: "corp-hub", userId: uuid(2), cloudflareSubject: uuid(3), isActive: true };
for (const payload of [mapping, { ...mapping, extra: 1 }, ...Object.keys(mapping).map((key) => without(mapping, key)), { ...mapping, userId: "x" }, { ...mapping, cloudflareSubject: "x" }, { ...mapping, isActive: 1 }]) {
  identityInputs.push({ payload, ok: contract.identityInput.safeParse(payload).success });
}

// ── 認可の URL ──
const config = { githubClientId: "gh id", githubClientSecret: "s", githubRedirectUri: "https://id.example/auth/github/callback",
  googleClientId: "goog", googleClientSecret: "s", googleRedirectUri: "https://id.example/auth/google/callback", googleOidcHostedDomains: "",
  discordClientId: "disc", discordClientSecret: "s", discordRedirectUri: "https://id.example/auth/discord/callback" };
const nonce = "n".repeat(43), codeVerifier = "v".repeat(43), state = "link:00000000-0000-4000-8000-000000000000";
Object.assign(globalThis.deps, { config, createGoogleOidcRequest: async (_, c) => ({ ...c, nonce, codeVerifier }), createLinkStateToken: () => state });
const googleClient = await load("auth/google-oidc-client.ts", "createHash, config, AppError, createGoogleOidcRequest");
globalThis.deps.startGoogleOidc = googleClient.startGoogleOidc;
const link = await load("auth/oauth-link.ts", "config, redis, createLinkStateToken, startGoogleOidc");
const urls = {};
for (const provider of ["github", "google", "discord"]) urls[provider] = (await link.createOAuthLinkGrant(provider, "u")).authorizationUrl;
const googleConfigs = [];
for (const patch of [{}, { googleOidcHostedDomains: " Example.com " }, { googleOidcHostedDomains: "a.example,b.example" }, { googleOidcHostedDomains: "," },
  { googleOidcHostedDomains: "localhost" }, { googleOidcHostedDomains: "a..example" }, { googleRedirectUri: "http://id.example/cb" }, { googleRedirectUri: "http://localhost:8080/cb" },
  { googleRedirectUri: "http://[::1]/cb" }, { googleRedirectUri: "https://u@id.example/cb" }, { googleRedirectUri: "https://id.example/cb#x" }, { googleRedirectUri: "x" },
  { googleClientId: " " }]) {
  const before = { ...config };
  Object.assign(config, patch);
  googleConfigs.push({ patch, ...await outcome(() => googleClient.startGoogleOidc(state)) });
  Object.assign(config, before);
}

const data = { now: NOW, team: TEAM, googleJwk, edgeJwk: e1, google, googleKeys, edgeKeys, edgeAssertions, identities, cookies, inputs, enterprise, connectionInputs, identityInputs,
  link: { config, state, nonce, codeVerifier, urls, googleConfigs } };
console.log("// Generated by external_samples.mjs\n#pragma once\n#include <string_view>\n// 1 つの文字列リテラルの長さの上限を避けて分ける。");
const parts = JSON.stringify(data, null, 1).match(/[\s\S]{1,8000}/g);
console.log("inline constexpr std::string_view external_samples =\n" + parts.map((part) => '    R"node(' + part + ')node"').join("\n") + ";");
