// 切り替えと戻しの通し稽古。使い捨ての Postgres / Redis と、作り物の利用者・project だけを使う。
//
//   CERNERE_IMAGE=<image> node native/deploy/rehearsal.mjs --node <Node 版と画面をビルド済みの checkout>
//
// 先に、動いている Node 版の隣で C++ 版の点検 (check) を流す。
// Node 版 → C++ 版 (コンテナ) → Node 版 → C++ 版 の順に入れ替え、その度に次を確かめる:
//   前の版が出したログイン・token・接続・データを次の版が続きとして使えること、新しいログイン、鍵の公開、止まる時間。
// 画面の配信 (frontend/serve) は動かしたままにする。本番と同じく、利用者の要求はここを通る。
import { firstInstall } from "./first-install.mjs";
import assert from "node:assert/strict";
import { execFileSync, spawn } from "node:child_process";
import { createHash, generateKeyPairSync, randomBytes, randomUUID, sign } from "node:crypto";
import { existsSync, mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { connect as connectTls } from "node:tls";
import { fileURLToPath } from "node:url";
import { parseArgs } from "node:util";

const { values: options } = parseArgs({ options: { node: { type: "string" }, keep: { type: "boolean" } } });
assert(options.node, "--node <checkout> is required");
assert(process.env.CERNERE_IMAGE, "CERNERE_IMAGE is required");
const root = fileURLToPath(new URL("../../", import.meta.url));
const work = join(tmpdir(), "cernere-rehearsal-" + randomBytes(4).toString("hex"));
mkdirSync(work);

const PORT = 18086, LINK = 18087, WEB = 15173, PG = 55532, REDIS = 56479;
const backend = `http://127.0.0.1:${PORT}`, web = `http://127.0.0.1:${WEB}`, publicUrl = "https://id.rehearsal.example";
const docker = (...args) => execFileSync("docker", args, { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"] }).trim();
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const url = (bytes) => Buffer.from(bytes).toString("base64url");
const sha256 = (bytes) => createHash("sha256").update(bytes).digest();
const quiet = (run) => { try { run(); } catch { /* 無ければそのまま */ } };

// ── 使い捨ての DB と設定 (値はこの場で作る) ──
const secrets = { pg: randomBytes(12).toString("hex"), redis: randomBytes(12).toString("hex") };
const cleanup = () => { for (const name of ["rh-cernere", "rh-cernere-migrate", "rh-cernere-check", "rh-pg", "rh-redis"]) quiet(() => docker("rm", "-f", name)); };
cleanup();
docker("run", "-d", "--name", "rh-pg", "-p", `127.0.0.1:${PG}:5432`, "-e", "POSTGRES_USER=cernere", "-e", `POSTGRES_PASSWORD=${secrets.pg}`, "-e", "POSTGRES_DB=cernere", "postgres:17-alpine");
docker("run", "-d", "--name", "rh-redis", "-p", `127.0.0.1:${REDIS}:6379`, "redis:7-alpine", "redis-server", "--requirepass", secrets.redis, "--appendonly", "yes");
const sql = (text) => execFileSync("docker", ["exec", "-i", "rh-pg", "psql", "-U", "cernere", "-d", "cernere", "-v", "ON_ERROR_STOP=1", "-qtA"], { input: text, encoding: "utf8" }).trim();
for (let i = 0; ; ++i) {
  try { docker("exec", "rh-pg", "pg_isready", "-h", "127.0.0.1", "-U", "cernere"); break; } catch (error) { if (i > 60) throw error; await sleep(500); }
}
const paseto = generateKeyPairSync("ed25519");
const jwk = paseto.privateKey.export({ format: "jwk" });
const settings = {
  PATH: process.env.PATH, HOME: process.env.HOME,
  LISTEN_HOST: "127.0.0.1", LISTEN_PORT: String(PORT), CERNERE_ENV: "production", CERNERE_TRUSTED_PROXIES: "127.0.0.1,::1",
  DATABASE_URL: `postgres://cernere:${secrets.pg}@127.0.0.1:${PG}/cernere`, REDIS_URL: `redis://:${secrets.redis}@127.0.0.1:${REDIS}`,
  CERNERE_MIGRATIONS_SKIP: "glab", // 空の DB から始めるため (PORTING.md §2.4)。本番の DB には適用済み
  JWT_SECRET: randomBytes(32).toString("hex"), CERNERE_SECRET_KEY: randomBytes(32).toString("base64"),
  CERNERE_PASETO_KID: "rehearsal", CERNERE_PASETO_SECRET_KEY: Buffer.concat([Buffer.from(jwk.d, "base64url"), Buffer.from(jwk.x, "base64url")]).toString("base64"), CERNERE_PASETO_PUBLIC_KEY: Buffer.from(jwk.x, "base64url").toString("base64"),
  FRONTEND_URL: publicUrl, CERNERE_PUBLIC_URL: publicUrl, WEBAUTHN_RP_ID: "id.rehearsal.example", WEBAUTHN_ORIGINS: publicUrl,
  GITHUB_CLIENT_ID: "rehearsal", GITHUB_CLIENT_SECRET: "rehearsal", GITHUB_REDIRECT_URI: `${publicUrl}/auth/github/callback`,
  GOOGLE_CLIENT_ID: "rehearsal", GOOGLE_CLIENT_SECRET: "rehearsal", GOOGLE_REDIRECT_URI: `${publicUrl}/auth/google/callback`,
};

// サービス間の接続の受け口は C++ 版だけにある。口は、コンテナの外のサービスが探すフォルダに出来る。
const linkKey = generateKeyPairSync("ed25519"), runtime = join(work, "run");
mkdirSync(runtime, { mode: 0o700 });
const link = { CERNERE_SERVICE_LINK_KEY: linkKey.privateKey.export({ type: "pkcs8", format: "pem" }), CERNERE_SERVICE_LINK_PORT: String(LINK), CERNERE_SERVICE_LINK_HOST: "127.0.0.2", XDG_RUNTIME_DIR: runtime };
const linkSocket = join(runtime, "celeritas", "cernere.sock");
/** 別の PC のサービスから見える鍵の指紋。 */
const linkFingerprint = () => new Promise((resolve, reject) => {
  const socket = connectTls({ host: link.CERNERE_SERVICE_LINK_HOST, port: LINK, rejectUnauthorized: false }, () => {
    const spki = socket.getPeerX509Certificate().publicKey.export({ type: "spki", format: "der" });
    socket.destroy();
    resolve(sha256(spki).toString("hex"));
  });
  socket.setTimeout(10_000, () => socket.destroy(new Error("the service link did not answer")));
  socket.on("error", reject);
});
async function verifyLink(output) {
  const expected = sha256(linkKey.publicKey.export({ type: "spki", format: "der" })).toString("hex");
  for (let i = 0; !output().includes("service link open"); ++i) { assert(i < 100, "the service link did not open"); await sleep(50); }
  assert(output().includes(expected));
  assert.equal(await linkFingerprint(), expected);
  assert(existsSync(linkSocket), "no endpoint for the services on this machine");
}

// ── 2 つの版の起動と停止 ──
const outputs = {};
let running; // いま動いている版
function launch(label, command, args, cwd, env) {
  const child = spawn(command, args, { cwd, env, stdio: ["ignore", "pipe", "pipe"] });
  outputs[label] = "";
  for (const stream of [child.stdout, child.stderr]) stream.on("data", (chunk) => { outputs[label] += chunk; });
  child.done = new Promise((resolve) => child.on("exit", (code, signal) => resolve(code ?? signal)));
  return child;
}
const versions = {
  node: () => launch("node", process.execPath, ["dist/bootstrap.js"], join(options.node, "server"), settings),
  native: () => launch("native", "sh", [join(root, "native/deploy/cernere-container.sh"), "serve"], root, { ...settings, ...link, CERNERE_KEY_MODE: "vault", CERNERE_IMAGE: process.env.CERNERE_IMAGE, CERNERE_CONTAINER_NAME: "rh-cernere", VESTIGIUM_LOGS_DIR: join(work, "vestigium"), LOG_DIR: join(work, "auth") }),
};
async function start(version) {
  const child = versions[version](), begun = Date.now();
  let ended;
  child.done.then((code) => { ended = code; });
  for (;;) {
    if (ended !== undefined) throw new Error(`${version} stopped at startup (${ended})\n${outputs[version].slice(-2000)}`);
    // 残っていた前のコンテナが答えることもあるので、この起動の待受の行も待つ。
    try { if (/listening on http/i.test(outputs[version]) && (await fetch(backend + "/health")).ok) return { child, version, ms: Date.now() - begun }; } catch { /* まだ */ }
    if (Date.now() - begun > 120_000) throw new Error(`${version} did not start\n${outputs[version].slice(-2000)}`);
    await sleep(50);
  }
}
async function stop(running) {
  running.child.kill("SIGTERM");
  const code = await Promise.race([running.child.done, sleep(30_000).then(() => "timeout")]);
  assert.notEqual(code, "timeout", `${running.version} did not stop`);
  return code;
}

// ── 要求 (利用者と同じく画面の配信を通る) ──
async function call(path, { body, token, headers = {} } = {}) {
  const response = await fetch(web + path, {
    method: body === undefined ? "GET" : "POST",
    headers: { "Content-Type": "application/json", Origin: publicUrl, ...(token ? { Authorization: `Bearer ${token}` } : {}), ...headers },
    ...(body === undefined ? {} : { body: JSON.stringify(body) }),
  });
  const text = await response.text();
  let data = null;
  try { data = JSON.parse(text); } catch { /* JSON でない応答 */ }
  return { status: response.status, data };
}
const ok = (reply, status = 200) => { assert.equal(reply.status, status, JSON.stringify(reply.data)); return reply.data; };

/** 1 本の WebSocket。届いたものを順に読む。 */
async function openSocket(path, token) {
  const socket = new WebSocket(web.replace("http", "ws") + path, ["bearer", token]);
  const inbox = [], waiting = [];
  socket.onmessage = ({ data }) => { const message = JSON.parse(data); if (message.type === "ping") return; (waiting.shift() ?? ((m) => inbox.push(m)))(message); };
  const closed = new Promise((resolve) => { socket.onclose = ({ code }) => resolve(code); });
  const read = () => inbox.length ? Promise.resolve(inbox.shift()) : Promise.race([new Promise((resolve) => waiting.push(resolve)), closed.then((code) => ({ type: "closed", code })), sleep(10_000).then(() => { throw new Error("no message"); })]);
  return { socket, closed, read };
}
/**
 * Node 版は起動の直後に、つながったばかりの接続をまれに切る (C++ 版では起きていない)。
 * Node 版のときだけ、利用側と同じくつなぎ直して送り直す。C++ 版が切ったら失敗にする。
 */
let reconnects = 0;
async function mayReconnect(reply, tries) {
  if (reply.type !== "closed" || running.version !== "node" || tries >= 20) return false;
  ++reconnects;
  await sleep(250); // 続けてつなぐと、また切られることがある
  return true;
}
async function connect(path, token) {
  let link;
  const establish = async () => {
    for (let tries = 0; ; ++tries) {
      link = await openSocket(path, token);
      const first = await link.read();
      if (await mayReconnect(first, tries)) continue;
      assert.equal(first.type, "connected", JSON.stringify(first));
      return;
    }
  };
  await establish();
  return { get closed() { return link.closed; }, close: () => link.socket.close(), async request(module, action, payload = {}) {
    for (let tries = 0; ; ++tries) {
      link.socket.send(JSON.stringify({ type: "module_request", module, action, payload }));
      const reply = await link.read();
      if (await mayReconnect(reply, tries)) { await establish(); continue; }
      assert.equal(reply.type, "module_response", JSON.stringify(reply));
      return reply.payload;
    }
  } };
}

// ── 作り物の利用者・project ──
const alice = randomUUID(), projectSecret = randomBytes(16).toString("hex");
const passkey = generateKeyPairSync("ed25519"), credentialId = url(randomBytes(32));
let counter = 0;
async function passkeyLogin() {
  const { options: request, challengeOwner } = ok(await call("/api/auth/passkey/login-begin", { body: {} }));
  const clientData = Buffer.from(JSON.stringify({ type: "webauthn.get", challenge: request.challenge, origin: publicUrl, crossOrigin: false }));
  const count = Buffer.alloc(4);
  count.writeUInt32BE(++counter);
  const authenticatorData = Buffer.concat([sha256("id.rehearsal.example"), Buffer.from([0x1d]), count]);
  const signature = sign(null, Buffer.concat([authenticatorData, sha256(clientData)]), passkey.privateKey);
  return ok(await call("/api/auth/passkey/login-finish", { body: { challengeOwner, response: { id: credentialId, rawId: credentialId, type: "public-key", clientExtensionResults: {},
    response: { clientDataJSON: url(clientData), authenticatorData: url(authenticatorData), signature: url(signature) } } } }));
}
async function projectLogin() {
  return ok(await call("/api/auth/login", { body: { grant_type: "project_credentials", client_id: "rehearsal-client", client_secret: projectSecret } })).accessToken;
}
async function seed() {
  // bcrypt は Node 版の部品で作る。
  const hash = execFileSync(process.execPath, ["-e", "require('bcryptjs').hash(process.env.S,10).then(h=>console.log(h))"], { cwd: join(options.node, "server"), env: { ...settings, S: projectSecret }, encoding: "utf8" }).trim();
  const cose = Buffer.concat([Buffer.from("a4010103272006215820", "hex"), Buffer.from(passkey.publicKey.export({ format: "jwk" }).x, "base64url")]);
  const definition = { project: { key: "rehearsal", name: "Rehearsal", description: "" }, service_scopes: ["memo:read"], profile_access: { users: "all", read: ["displayName"], write: ["displayName"] } };
  sql(`INSERT INTO users (id, login, display_name, role, access_status) VALUES ('${alice}', 'alice', 'Alice', 'admin', 'active');
    INSERT INTO passkeys (id, user_id, credential_id, public_key) VALUES (gen_random_uuid(), '${alice}', '${credentialId}', '\\x${cose.toString("hex")}');
    INSERT INTO managed_projects (key, storage_slug, name, client_id, client_secret_hash, schema_definition) VALUES ('rehearsal', 'rehearsal', 'Rehearsal', 'rehearsal-client', '${hash}', '${JSON.stringify(definition)}');`);
}

// ── 確かめること ──
const history = []; // 前までの版が出したもの
let published;
async function verify(label) {
  const before = history.at(-1);
  // 公開している鍵と案内は変わらない。
  const now = { oidc: ok(await call("/.well-known/openid-configuration")), paseto: ok(await call("/.well-known/cernere-public-key")) };
  const jwks = await fetch(web + new URL(now.oidc.jwks_uri).pathname);
  assert.equal(jwks.status, 200);
  now.jwks = await jwks.json();
  assert(now.jwks.keys.length > 0);
  if (published) assert.deepEqual(now, published);
  published = now;
  assert.equal((await fetch(web + "/")).status, 200); // 画面 (埋め込みの許可を backend に聞く)

  if (before) {
    assert.equal(ok(await call("/api/auth/me", { token: before.login.accessToken })).id ?? alice, alice);
    assert.equal(ok(await call("/api/auth/verify", { body: { token: before.project } })).valid, true);
    const resumed = await connect("/auth", before.login.accessToken);
    assert.equal((await resumed.request("profile", "get")).bio, before.bio);
    resumed.close();
    // 前の版の更新用 token は 1 回だけ使え、使い終えたものは断る。
    before.refreshed = ok(await call("/api/auth/refresh", { body: { refreshToken: before.login.refreshToken } }));
    ok(await call("/api/auth/me", { token: before.refreshed.accessToken }));
    const service = await connect("/ws/project", before.project);
    assert.deepEqual(await service.request("managed_project", "get_user_data", { userId: alice, columns: [before.column] }), { [before.column]: before.label });
    service.close();
  }

  // 新しいログインと書き込み。
  const login = await passkeyLogin(), project = await projectLogin(), bio = `written by ${label}`, column = `note_${history.length}`;
  const user = await connect("/auth", login.accessToken);
  await user.request("profile", "update", { bio });
  const service = await connect("/ws/project", project);
  const columns = Object.fromEntries([...history, { column }].map((entry) => [entry.column, { type: "text", module: "memo", nullable: true }]));
  await service.request("managed_project", "update_schema", { user_data: { columns } });
  await service.request("managed_project", "set_user_data", { userId: alice, data: { [column]: label } });
  ok(await call("/api/auth/service-token", { body: { client_id: "rehearsal-client", client_secret: projectSecret, target_project_key: "rehearsal" } }));
  assert.equal((await call("/api/auth/login", { body: { grant_type: "project_credentials", client_id: "rehearsal-client", client_secret: "wrong" } })).status, 401);
  history.push({ label, login, project, bio, column });
  return { user, service };
}
const state = () => sql(`SELECT 'migrations ' || count(*) || ' ' || md5(string_agg(version, ',' ORDER BY version)) FROM _migrations;
  SELECT 'columns ' || count(*) || ' ' || md5(string_agg(table_name || '.' || column_name || ':' || data_type, ',' ORDER BY table_name, column_name)) FROM information_schema.columns WHERE table_schema = 'public' AND table_name <> 'project_data_rehearsal';`);

/** 切り替えの間、画面越しの要求が何秒失敗したか。 */
async function swap(from, to, open) {
  let failures = 0, firstFailure = 0, lastFailure = 0, polling = true;
  const poll = (async () => {
    while (polling) {
      let good = false;
      try { good = (await fetch(web + "/api/auth/me", { signal: AbortSignal.timeout(2000) })).status === 401; } catch { /* 失敗に数える */ }
      if (!good) { ++failures; firstFailure ||= Date.now(); lastFailure = Date.now(); }
      await sleep(20);
    }
  })();
  const stopped = await stop(from);
  await Promise.all([open.user.closed, open.service.closed]); // つながっていた接続は切れる (クライアントがつなぎ直す)
  const next = await start(to);
  await sleep(300);
  polling = false;
  await poll;
  console.log(`  ${from.version} (exit ${stopped}) -> ${to}: ready in ${next.ms} ms, requests failed for ${failures ? lastFailure - firstFailure : 0} ms`);
  return next;
}
const resident = (running) => running.version === "native"
  ? docker("stats", "--no-stream", "--format", "{{.MemUsage}}", "rh-cernere").split(" / ")[0]
  : (Number(/VmRSS:\s+(\d+)/.exec(readFileSync(`/proc/${running.child.pid}/status`, "utf8"))[1]) / 1024).toFixed(1) + "MiB";

let frontend;
try {
  // Dedicated synthetic DB and Redis namespace. No live keys or accounts.
  sql("CREATE DATABASE first_install");
  await firstInstall({
    work,
    base: {
      PATH: settings.PATH, HOME: settings.HOME, LISTEN_HOST: "127.0.0.1", LISTEN_PORT: String(PORT),
      DATABASE_URL: settings.DATABASE_URL.replace(/\/cernere$/, "/first_install"), REDIS_URL: settings.REDIS_URL, REDIS_DB: "13",
      CERNERE_ENV: "production", CERNERE_MIGRATIONS_SKIP: "glab", FRONTEND_URL: publicUrl, CERNERE_PUBLIC_URL: publicUrl,
      WEBAUTHN_RP_ID: settings.WEBAUTHN_RP_ID, WEBAUTHN_ORIGINS: publicUrl, CERNERE_IMAGE: process.env.CERNERE_IMAGE,
    },
    launch: (action, env, number) => spawn("sh", [join(root, "native/deploy/cernere-container.sh"), action], {
      cwd: root, env: { ...env, CERNERE_CONTAINER_NAME: "rh-fresh-" + number }, stdio: ["ignore", "pipe", "pipe"],
    }),
    sql: (input) => execFileSync("docker", ["exec", "-i", "rh-pg", "psql", "-U", "cernere", "-d", "first_install", "-v", "ON_ERROR_STOP=1", "-qtA"],
      { input, stdio: ["pipe", "ignore", "pipe"] }),
  });
  running = await start("node");
  frontend = launch("web", process.execPath, ["serve/index.mjs"], join(options.node, "frontend"), { PATH: process.env.PATH, HOST: "127.0.0.1", PORT: String(WEB), VITE_BACKEND_URL: backend });
  await sleep(500);
  await seed();
  const initial = state();
  // Node 版が動いたまま、同じ設定で点検できる。何も書かず、パスワードの違いも見つける。
  const check = async (env) => {
    const child = launch("check", "sh", [join(root, "native/deploy/cernere-container.sh"), "check"], root, { ...settings, ...env, CERNERE_IMAGE: process.env.CERNERE_IMAGE, CERNERE_CONTAINER_NAME: "rh-cernere" });
    return { code: await child.done, output: outputs.check };
  };
  const passed = await check({});
  assert(passed.code === 0 && /migrations: none pending/.test(passed.output) && /stored signing key is readable/.test(passed.output), passed.output);
  assert.equal((await check({ CERNERE_KEY_MODE: "vault" })).code, 0);
  for (const name of ["JWT_SECRET", "CERNERE_SECRET_KEY", "CERNERE_PASETO_SECRET_KEY", "CERNERE_PASETO_PUBLIC_KEY"]) {
    assert.notEqual((await check({ CERNERE_KEY_MODE: "vault", [name]: "" })).code, 0);
  }
  const wrong = await check({ DATABASE_URL: settings.DATABASE_URL.replace(secrets.pg, "wrong-password") });
  assert(wrong.code !== 0 && /error database/.test(wrong.output) && !wrong.output.includes("wrong-password"), wrong.output);
  assert(/service link: off/.test(passed.output), passed.output);
  const linked = await check(link);
  assert(linked.code === 0 && /ok +service link: opens on this machine and 127\.0\.0\.2/.test(linked.output), linked.output);
  const unreachable = await check({ ...link, CERNERE_SERVICE_LINK_HOST: "10.255.255.254" }); // この機械に無いアドレス
  assert(unreachable.code !== 0 && /error service link/.test(unreachable.output), unreachable.output);
  assert.equal(state(), initial);
  console.log("ok check runs beside node");
  const steps = ["node", "native", "node", "native"];
  let open;
  for (const [index, version] of steps.entries()) {
    if (index > 0) running = await swap(running, version, open);
    open = await verify(`${version} ${index + 1}`);
    assert.equal(state(), initial, "migrations or shared tables changed"); // どちらの版で起動しても DB の形は変わらない
    if (version === "native") {
      await verifyLink(() => outputs.native);
      assert.equal((await check(link)).code, 0); // 動いている受け口の隣でも点検できる
      await verifyLink(() => outputs.native);
    }
    console.log(`ok ${index + 1} ${version}: resident ${resident(running)}`);
  }

  // 起動役が強制終了されても、次の起動が残ったコンテナを片付ける。
  running.child.kill("SIGKILL");
  await running.child.done;
  running = await start("native");
  ok(await call("/api/auth/me", { token: history.at(-1).login.accessToken }));
  console.log("ok 5 native restarts after its launcher was killed");
  await verifyLink(() => outputs.native); // 残っていた口も引き継ぐ
  assert.equal(await stop(running), 0);
  assert(!existsSync(linkSocket));
  running = undefined;

  // 設定が足りなければ起動しない。
  const refused = launch("refused", "sh", [join(root, "native/deploy/cernere-container.sh"), "serve"], root, { ...settings, LISTEN_HOST: "", CERNERE_IMAGE: process.env.CERNERE_IMAGE, CERNERE_CONTAINER_NAME: "rh-cernere" });
  assert.notEqual(await refused.done, 0);
  console.log("ok 6 native refuses to start without LISTEN_HOST in production");
  const secretsSeen = Object.values(outputs).join("").match(new RegExp(["PRIVATE KEY", secrets.pg, secrets.redis, settings.JWT_SECRET, projectSecret].join("|")));
  assert.equal(secretsSeen, null, "a secret reached the output");
  console.log(`rehearsal passed (reconnected ${reconnects} times)`);
} catch (error) {
  for (const [label, text] of Object.entries(outputs)) writeFileSync(join(work, label + ".log"), text);
  console.error(`failed: ${error.stack}\nlogs: ${work}`);
  if (running) console.error(`last output of ${running.version}:\n${outputs[running.version].split("\n").slice(-20).join("\n")}`); // 秘密は使い捨て
  process.exitCode = 1;
} finally {
  if (running) { running.child.kill("SIGTERM"); await Promise.race([running.child.done, sleep(15_000)]); }
  frontend?.kill("SIGTERM");
  if (!options.keep) cleanup();
}
