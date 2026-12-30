// Synthetic, isolated database only. Exercise the migration and server entry points.
// Capture subprocess output in memory only; never include HTTP bodies, keys or SQL in diagnostics.
import assert from "node:assert/strict";
import { createHash, generateKeyPairSync, randomBytes, randomUUID, sign } from "node:crypto";
import { chmodSync, mkdirSync, readFileSync, renameSync, statSync, symlinkSync, unlinkSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { setTimeout as sleep } from "node:timers/promises";

export async function firstInstall({ work, base, launch, sql }) {
  const directory = join(work, "keys"), file = join(directory, "cernere-root-v1");
  mkdirSync(directory, { mode: 0o700 });
  const origin = "https://id.rehearsal.example";
  const backend = "http://127.0.0.1:" + base.LISTEN_PORT;
  const env = { ...base, CERNERE_KEY_DIR: directory, CERNERE_KEY_MODE: "local", CERNERE_DEVICE_SESSIONS_ENABLED: "true" };
  const output = [];
  let number = 0;
  function run(action, settings = env) {
    const child = launch(action, settings, ++number);
    for (const stream of [child.stdout, child.stderr]) stream.on("data", (chunk) => output.push(chunk.toString()));
    child.done = new Promise((resolve) => child.once("close", resolve));
    return child;
  }
  async function expect(action, success, settings) {
    const code = await run(action, settings).done;
    assert(code !== null && (success ? code === 0 : code !== 0), action + " unexpected exit");
  }
  await expect("check", false);
  await expect("migrate", false, { ...env, JWT_SECRET: randomBytes(32).toString("hex") });
  assert.throws(() => statSync(file), { code: "ENOENT" });
  await Promise.all([expect("migrate", true), expect("migrate", true)]);
  assert.equal(statSync(file).mode & 0o777, 0o600);
  const saved = readFileSync(file);
  assert.equal(saved.length, 64);
  await expect("check", true);
  console.log("ok first install: concurrent provisioning, read-only check, no mixed key sources");

  const user = randomUUID(), credential = randomBytes(32).toString("base64url"), pair = generateKeyPairSync("ed25519");
  const cose = Buffer.concat([Buffer.from("a4010103272006215820", "hex"), Buffer.from(pair.publicKey.export({ format: "jwk" }).x, "base64url")]);
  sql(`INSERT INTO users(id,login,display_name,role,access_status) VALUES ('${user}','fixture','Fixture','general','active');
       INSERT INTO passkeys(id,user_id,credential_id,public_key) VALUES(gen_random_uuid(),'${user}','${credential}','\\x${cose.toString("hex")}');`);
  async function request(path, body, token) {
    const response = await fetch(backend + path, { method: body ? "POST" : "GET",
      headers: { Origin: origin, "Content-Type": "application/json", ...(token ? { Authorization: "Bearer " + token } : {}) },
      body: body && JSON.stringify(body), signal: AbortSignal.timeout(5000) });
    assert.equal(response.status, 200, path);
    return response.json();
  }
  const sha = (bytes) => createHash("sha256").update(bytes).digest();
  const url = (bytes) => bytes.toString("base64url");
  async function login(counter) {
    const { options, challengeOwner } = await request("/api/auth/passkey/login-begin", {});
    const data = Buffer.from(JSON.stringify({ type: "webauthn.get", challenge: options.challenge, origin, crossOrigin: false }));
    const auth = Buffer.concat([sha("id.rehearsal.example"), Buffer.from([0x1d, 0, 0, 0, counter])]);
    const sig = sign(null, Buffer.concat([auth, sha(data)]), pair.privateKey);
    return request("/api/auth/passkey/login-finish", { challengeOwner, response: { id: credential, rawId: credential,
      type: "public-key", clientExtensionResults: {}, response: { clientDataJSON: url(data), authenticatorData: url(auth), signature: url(sig) } } });
  }
  let previous, published;
  for (const iteration of [1, 2]) {
    const server = run("serve");
    try {
      for (let i = 0; ; ++i) {
        assert(i < 300 && server.exitCode === null, "startup failed");
        try { if ((await fetch(backend + "/health")).ok) break; } catch {}
        await sleep(100);
      }
      const oidc = await request("/.well-known/openid-configuration");
      const keys = [await request(new URL(oidc.jwks_uri).pathname), await request("/.well-known/cernere-public-key")];
      if (previous) {
        assert.deepEqual(keys, published);
        await request("/api/auth/me", undefined, previous.accessToken);
        const refreshed = await request("/api/auth/refresh", { refreshToken: previous.refreshToken });
        await request("/api/auth/me", undefined, refreshed.accessToken);
      }
      previous = await login(iteration);
      await request("/api/auth/me", undefined, previous.accessToken);
      published = keys;
    } finally {
      server.kill("SIGTERM");
      assert.equal(await server.done, 0);
    }
  }
  assert(readFileSync(file).equals(saved));
  console.log("ok first install: restart, passkey, access and refresh, stable OIDC and PASETO");
  chmodSync(file, 0o644);
  await expect("check", false);
  chmodSync(file, 0o600);
  renameSync(file, file + ".saved");
  await expect("migrate", false);
  assert.throws(() => statSync(file), { code: "ENOENT" });
  symlinkSync(file + ".saved", file);
  await expect("check", false);
  unlinkSync(file);
  const other = randomBytes(32);
  for (const invalid of [Buffer.alloc(1), randomBytes(64), Buffer.concat([other, sha(other)])]) {
    writeFileSync(file, invalid, { mode: 0o600 });
    await expect("migrate", false);
    await expect("check", false);
    assert(readFileSync(file).equals(invalid));
  }
  renameSync(file + ".saved", file);
  await expect("check", true);
  sql(`INSERT INTO user_recovery_codes(id,user_id,secret_digest,key_id,generation)
       VALUES('fixture-id','${user}','unused','unrelated',0)`);
  await expect("check", false);
  sql("UPDATE user_recovery_codes SET revoked_at=now()");
  await expect("check", true);
  sql("UPDATE oidc_signing_keys SET is_current=false WHERE is_current");
  await expect("check", false);
  await expect("migrate", false);
  assert(readFileSync(file).equals(saved));
  const logs = output.join("");
  for (const value of [saved.subarray(0, 32).toString("hex"), saved.subarray(0, 32).toString("base64"), previous.accessToken,
                       previous.refreshToken, "PRIVATE KEY", base.DATABASE_URL, base.REDIS_URL]) assert(!logs.includes(value), "sensitive output");
  console.log("ok first install: missing, permissions, symlink, damage, foreign root, missing signing key and output");
}
