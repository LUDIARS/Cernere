// GLab の在籍と GitHub 連携の Node 版の値。server の実装をそのまま動かし、通信だけを差し替える。
//   node native/tests/glab_samples.mjs > native/tests/glab_samples.hpp
import crypto from "node:crypto";
import { AppError, load, outcome, print } from "./node_reference.mjs";

const NOW = new Date("2027-01-15T08:00:00.000Z"), BEFORE = new Date("2026-04-01T00:00:00.000Z"), LATER = new Date("2026-10-01T00:00:00.000Z");
globalThis.deps = { crypto, AppError };
const policy = await load("glab/membership-policy.ts", "x");
const { readGlabConfig } = await load("glab/glab-config.ts", "x");
const app = await load("glab/github-app.ts", "crypto");
Object.assign(globalThis.deps, policy, { GithubApiError: app.GithubApiError });
const { createGithubOrgClient } = await load("glab/github-org-client.ts", "GithubApiError, GLAB_ORG_SETTINGS");
const { reconcile } = await load("glab/reconcile.ts", "x");
const webhook = await load("glab/github-webhook.ts", "crypto, repoGrants");

const env = { CERNERE_GLAB_ORGANIZATION_ID: "22222222-2222-4222-8222-222222222222", CERNERE_GLAB_GITHUB_ORG: "glab-org", CERNERE_GLAB_GITHUB_APP_ID: "123", CERNERE_GLAB_GITHUB_INSTALLATION_ID: "456",
  CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY: "-----BEGIN PRIVATE KEY-----\\nAAAA\\nBBBB\\n-----END PRIVATE KEY-----\\n", CERNERE_GLAB_GITHUB_WEBHOOK_SECRET: "w".repeat(16) };
const configs = [];
const drop = (key) => Object.fromEntries(Object.entries(env).filter(([k]) => k !== key));
for (const input of [env, {}, ...Object.keys(env).map(drop), { ...env, CERNERE_GLAB_ORGANIZATION_ID: " 22222222-2222-4222-8222-22222222222A " }, { ...env, CERNERE_GLAB_ORGANIZATION_ID: "glab" },
  { ...env, CERNERE_GLAB_GITHUB_ORG: "-x" }, { ...env, CERNERE_GLAB_GITHUB_ORG: "a/b" }, { ...env, CERNERE_GLAB_GITHUB_ORG: "a".repeat(101) }, { ...env, CERNERE_GLAB_GITHUB_APP_ID: "12a" }, { ...env, CERNERE_GLAB_GITHUB_INSTALLATION_ID: "" },
  { ...env, CERNERE_GLAB_GITHUB_WEBHOOK_SECRET: "w".repeat(15) }, { ...env, CERNERE_GLAB_GITHUB_APP_PRIVATE_KEY: "x" }, { ...env, CERNERE_GLAB_GITHUB_STUDENT_TEAM: " in-school ", CERNERE_GLAB_GITHUB_ALUMNI_TEAM: "ob" },
  { ...env, CERNERE_GLAB_GITHUB_STUDENT_TEAM: "alumni" }, { ...env, CERNERE_GLAB_GITHUB_ALUMNI_TEAM: "" }]) configs.push({ env: input, value: readGlabConfig(input) });

const transitions = [];
for (const current of [null, { status: "student", joinedAt: BEFORE, alumniAt: null }, { status: "alumni", joinedAt: BEFORE, alumniAt: LATER }]) {
  for (const action of ["join", "graduate", "restore_student"]) transitions.push({ current, action, value: policy.transition(current, action, NOW) });
}

const member = (userId, status, githubLogin) => ({ userId, displayName: "名前 " + userId, status, githubLogin });
const reconciles = [];
for (const [records, students, alumni] of [[[], [], []], [[], ["Stranger", "stranger", "x"], ["x", "Y"]],
  [[member("s1", "student", "OkStudent"), member("s2", "student", "missing"), member("s3", "student", "both"), member("a1", "alumni", "lingering"), member("a2", "alumni", "OK-ob"), member("a3", "alumni", "Both"), member("u1", "student", null)],
    ["okstudent", "LINGERING", "both", "stranger"], ["ok-ob", "BOTH"]]]) reconciles.push({ records, students, alumni, value: reconcile(records, students, alumni) });

const github = { org: "glab org", studentTeam: "students", alumniTeam: "alumni/ob" };
const page = (n, from = 0) => Array.from({ length: n }, (_, i) => ({ login: "user" + (from + i) }));
const operations = [];
for (const [name, run, replies] of [["login", (c) => c.loginForId(7), [[200, { login: "Seven" }]]], ["login なし", (c) => c.loginForId(7), [[404, {}]]], ["login の失敗", (c) => c.loginForId(7), [[500, {}]]], ["login が文字列でない", (c) => c.loginForId(7), [[200, { login: 5 }]]],
  ["追加", (c) => c.addToTeam("students", "a b"), [[200, {}]]], ["追加の失敗", (c) => c.addToTeam("students", "a"), [[403, {}]]], ["除外", (c) => c.removeFromTeam("alumni/ob", "a"), [[204, null]]], ["居ない人の除外", (c) => c.removeFromTeam("students", "a"), [[404, {}]]],
  ["除外の失敗", (c) => c.removeFromTeam("students", "a"), [[500, {}]]], ["一員", (c) => c.teamMembers("students"), [[200, page(100)], [200, [...page(2, 100), { login: null }, { login: "user1" }]], [200, [{ login: "invited" }, { login: "user2" }]]]],
  ["ちょうど 100 人", (c) => c.teamMembers("students"), [[200, page(100)], [200, []], [200, []]]], ["招待が見えない", (c) => c.teamMembers("students"), [[200, page(1)], [403, {}]]], ["一員の失敗", (c) => c.teamMembers("students"), [[404, {}]]],
  ["権限", (c) => c.grantTeamRepo("students", "glab-org/new app", "push"), [[204, null]]], ["権限の失敗", (c) => c.grantTeamRepo("students", "glab-org/app", "pull"), [[422, {}]]], ["名前の形", (c) => c.grantTeamRepo("students", "app", "push"), []],
  ["組織の設定", (c) => c.applyOrgSettings(), [[200, {}]]], ["組織の設定の失敗", (c) => c.applyOrgSettings(), [[403, {}]]]]) {
  const sent = [], rest = [...replies];
  const client = createGithubOrgClient(github, async (method, path, body) => { sent.push({ method, path, body: body ?? null }); const [status, data] = rest.shift(); return { status, data }; });
  const result = await outcome(async () => (await run(client)) ?? null);
  operations.push({ name, replies, sent, ...(result.error ? { error: result.error } : result) });
}

const secret = "w".repeat(16), body = '{"action":"created","x":"日本語"}';
const good = "sha256=" + crypto.createHmac("sha256", secret).update(body).digest("hex");
const signatures = [good, good.toUpperCase(), good.slice(7), "", "sha256=" + "0".repeat(64), "sha1=" + good.slice(7), good + "0"].map((header) => ({ header, value: webhook.verifyGithubSignature(secret, body, header) }));
const created = { action: "created", repository: { full_name: "glab-org/app", owner: { login: "GLAB-org" } }, sender: { id: 7 } };
const webhooks = [];
for (const [event, payload, status = null] of [["ping", {}], ["push", created], ["repository", null], ["repository", { ...created, action: "deleted" }], ["repository", { ...created, repository: { full_name: "x/y", owner: { login: "x" } } }],
  ["repository", { ...created, repository: undefined }], ["repository", { ...created, repository: { full_name: "", owner: { login: "glab-org" } } }], ["repository", created, "student"], ["repository", created, "alumni"], ["repository", created],
  ["repository", { ...created, sender: { id: "7" } }, "student"], ["repository", { ...created, sender: undefined }, "student"]]) {
  let recorded = null;
  const grants = [];
  const value = await webhook.handleGithubWebhook(event, payload, { github: { ...github, org: "glab-org" }, client: { grantTeamRepo: async (team, repo, permission) => { grants.push({ team, repo, permission }); } },
    creatorStatus: async (id) => (id === 7 && status ? { userId: "u7", status } : null), record: async (row) => { recorded = { ...row, grantedAt: row.grantedAt !== null }; } }, NOW);
  webhooks.push({ event, payload: payload ?? null, status, value, recorded, grants });
}

const pair = crypto.generateKeyPairSync("rsa", { modulusLength: 2048 });
const jwt = app.createAppJwt("123", pair.privateKey.export({ format: "pem", type: "pkcs8" }), 1000).split(".").slice(0, 2).join(".");
print("glab_samples", "glab_samples.mjs", "glab-membership", { now: NOW, configs, transitions, reconciles, operations, secret, body, signatures, webhooks, jwt });
