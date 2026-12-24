// ログイン通知と V.O.B (Discord) の登録の Node 版の値。server の実装をそのまま動かし、DB・通信・時計だけを差し替える。
//   NODE_PATH=<zod 4.5.4 を入れた node_modules> node native/tests/notify_vob_samples.mjs > native/tests/notify_vob_samples.hpp
// Ed25519 の秘密鍵は書き出さない。
import crypto from "node:crypto";
import { createRequire } from "node:module";
import { AppError, load, outcome, print } from "./node_reference.mjs";

const { z } = createRequire(process.env.NODE_PATH + "/")("zod");
const NOW = 1_800_000_000_000, DAY = 86_400_000;
const config = { frontendUrl: "https://id.example/app/", discordAlertBotToken: "alert-bot" };
globalThis.deps = { z, AppError, config, crypto, devError: () => {} };

/** 送った要求を残し、決めた応答を順に返す。 */
function network(...replies) {
  const sent = [];
  const fetchImpl = async (url, init) => {
    sent.push({ method: init.method, url, authorization: init.headers.Authorization, body: init.body ? JSON.parse(init.body) : null });
    const [status, body, headers = {}] = replies.shift();
    return { status, ok: status >= 200 && status < 300, headers: new Headers(headers), json: async () => body };
  };
  return { sent, fetchImpl };
}

// ── 通知の文面 ──
const alerts = await load("notify/alert-message.ts", "config");
const sender = await load("notify/discord-alert-sender.ts", "config");
const { backoffMs } = await load("notify/outbox-worker.ts", "x");
const details = [{}, { device: "Chrome / @everyone *x* <@123> `a` | \\ > # ~ _", country: "JP" }, { channel: "discord" }, { channel: "google" }, { count: 0 }, { count: 12 },
  { eligibleAt: "2027-01-16T08:00:00.123Z" }, { device: "", country: "" }, { eligibleAt: "x" }];
const kinds = ["session.new", "passkey.pairing_requested", "passkey.added", "passkey.removed", "recovery.requested", "recovery.cancelled", "recovery.completed", "recovery.code_reissued",
  "recovery.operator", "session.revoke_all", "alert_target.added", "alert_target.removed", "access.approved", "access.rejected", "access.locked", "access.unlocked", "access.requests_pending",
  "federation.joined", "federation.left", "federation.primary_changed"];
const messages = [];
for (const [kind, detail] of [...kinds.map((kind) => [kind, {}]), ...details.map((detail) => ["session.new", detail])]) {
  for (const discord of [false, true]) {
    messages.push({ kind, detail, discord, ...await outcome(() => alerts.renderAlertMessage(
      { id: "0f3c2a10-1111-4222-8333-944445555666", kind, detail, createdAt: new Date(NOW + 7) }, discord ? sender.escapeDiscord : undefined)) });
  }
}
const backoff = [];
for (const attempts of [0, 1, 2, 3, 7, 8, 50]) for (const random of [0, 0.25, 0.999, 1]) backoff.push({ attempts, random, value: backoffMs(attempts, () => random) });
const opened = [200, { id: "555555555555555555" }];
const dms = [];
for (const [name, replies, text = "本文 https://id.example/security"] of [["正常", [opened, [200, {}]]], ["長い本文", [opened, [200, {}]], "あ".repeat(2000)], ["DM を受け取らない", [opened, [403, {}]]],
  ["居ない相手", [[404, {}]]], ["多すぎる", [[429, {}, { "retry-after": "2.5" }]]], ["多すぎる (短い)", [[429, {}, { "retry-after": "0.2" }]]], ["多すぎる (無し)", [[429, {}]]],
  ["400", [[400, {}]]], ["500", [[500, {}]]], ["id なし", [[200, {}]]]]) {
  const { sent, fetchImpl } = network(...replies);
  let failure = null;
  try { await sender.sendDiscordDm("987654321098765432", text, fetchImpl); } catch (e) { failure = { message: e.message, permanent: e.permanent, retryAfterMs: e.retryAfterMs ?? 0 }; }
  dms.push({ name, replies, text, sent, failure });
}

// ── V.O.B ──
const vobConfig = await load("vob/vob-config.ts", "x");
const { requiresAdminApproval } = await load("vob/approval-window.ts", "x");
const { verifyDiscordSignature } = await load("vob/discord-signature.ts", "crypto");
const guild = await load("vob/discord-guild.ts", "x");
const notices = await load("vob/discord-admin-notice.ts", "x");
const commands = await load("vob/discord-commands.ts", "x");
const id = (n) => String(n).repeat(18);
const stored = { enabled: true, applicationId: id(1), publicKeyHex: "aB".repeat(32), botToken: "vob-bot", guildId: id(2), organizationId: "11111111-1111-4111-8111-111111111111", adminChannelId: id(3), approvalWindowDays: 7 };
const configs = [];
for (const patch of [{}, { enabled: false }, ...["applicationId", "publicKeyHex", "botToken", "guildId", "organizationId", "adminChannelId", "approvalWindowDays"].map((key) => ({ [key]: null })),
  { applicationId: ` ${id(1)}\n` }, { applicationId: "1234" }, { applicationId: "1".repeat(26) }, { applicationId: "１２３４５" }, { publicKeyHex: "zz".repeat(32) }, { publicKeyHex: "ab".repeat(31) }, { botToken: "  " },
  { guildId: "abc" }, { organizationId: "vob" }, { organizationId: "FFFFFFFF-FFFF-FFFF-FFFF-FFFFFFFFFFFF" }, { adminChannelId: "general" }, { adminChannelId: " " }, { approvalWindowDays: 0 }, { approvalWindowDays: 90 },
  { approvalWindowDays: 91 }, { approvalWindowDays: -1 }]) {
  const input = { ...stored, ...patch };
  configs.push({ input, value: vobConfig.parseVobConfig(input, " https://id.example// ") });
}
const approvals = [];
for (const joined of [null, NOW, NOW - 7 * DAY + 1, NOW - 7 * DAY, NOW + DAY]) for (const days of [0, 1, 7]) approvals.push({ joined, days, value: requiresAdminApproval(joined === null ? null : new Date(joined), new Date(NOW), days) });

const pair = crypto.generateKeyPairSync("ed25519");
const publicKeyHex = pair.publicKey.export({ format: "der", type: "spki" }).subarray(12).toString("hex");
const signatures = [];
const body = '{"type":1,"x":"登録"}', at = String(NOW / 1000);
const signed = (timestamp, text) => crypto.sign(null, Buffer.from(timestamp + text), pair.privateKey).toString("hex");
for (const [name, patch] of [["正常", {}], ["大文字の署名", { signatureHex: signed(at, body).toUpperCase() }], ["大文字の鍵", { publicKeyHex: publicKeyHex.toUpperCase() }], ["本文の違い", { rawBody: body + " " }],
  ["時刻の違い", { timestamp: String(NOW / 1000 + 1) }], ["300 秒前", { nowSec: NOW / 1000 + 300 }], ["301 秒前", { nowSec: NOW / 1000 + 301 }], ["300 秒先", { nowSec: NOW / 1000 - 300 }], ["301 秒先", { nowSec: NOW / 1000 - 301 }],
  ["短い署名", { signatureHex: signed(at, body).slice(2) }], ["壊れた署名", { signatureHex: "zz".repeat(64) }], ["空の署名", { signatureHex: "" }], ["空の時刻", { timestamp: "" }], ["時刻が数字でない", { timestamp: "1e9" }],
  ["13 桁の時刻", { timestamp: "1".repeat(13) }], ["別の鍵", { publicKeyHex: "ab".repeat(32) }], ["短い鍵", { publicKeyHex: "ab".repeat(31) }]]) {
  const input = { publicKeyHex, signatureHex: signed(at, body), timestamp: at, rawBody: body, nowSec: NOW / 1000, ...patch };
  signatures.push({ name, input, value: verifyDiscordSignature(input) });
}

const names = ["neko", "@everyone <@123456> **bold**\nfake", "a".repeat(200), "名".repeat(64), "名".repeat(65), " \u200b[x](y) `z` ~~ || > # \\ \u2028 ", "\u2060", "a_b"];
const sanitized = names.map((name) => ({ name, value: notices.sanitizeForNotice(name) }));
const noticeTexts = [];
for (const result of ["issued", "issued_needs_approval", "not_member", "already_linked", "pending_signup"]) {
  for (const [discordUsername, joined, expires] of [["@here", NOW - DAY, NOW + 1_800_000], [null, null, null], ["", null, null]]) {
    noticeTexts.push({ result, discordUserId: id(9), discordUsername, joined, expires, value: notices.formatAdminNotice(
      { result, discordUserId: id(9), discordUsername, guildJoinedAt: joined && new Date(joined), tokenExpiresAt: expires && new Date(expires) }) });
  }
}

const members = [];
for (const [status, reply, user = id(9)] of [[200, { user: { id: id(9), username: "neko", global_name: "ねこ" }, joined_at: "2026-01-02T03:04:05.678901+00:00" }], [200, { user: { id: id(9) }, joined_at: "2026-01-02T03:04:05+00:00" }],
  [200, { user: { id: id(9), username: "neko" }, joined_at: "いつか" }], [200, { user: { id: id(9), username: "neko" } }], [200, { user: { id: id(8) } }], [200, {}], [404, {}], [403, {}], [500, {}], [200, {}, "../x"]]) {
  const { sent, fetchImpl } = network([status, reply]);
  members.push({ http: status, reply, user, sent, ...await outcome(() => guild.fetchGuildMember("vob-bot", id(2), user, fetchImpl)) });
}

globalThis.deps.requiresAdminApproval = requiresAdminApproval;
const { handleVobInteraction } = await load("vob/vob-interactions.ts", "requiresAdminApproval");
const enabled = vobConfig.parseVobConfig(stored, "https://id.example/");
const command = { type: 2, guild_id: id(2), data: { name: "register" }, member: { user: { id: id(9), username: "neko" } } };
const interactions = [];
for (const [name, input, state = {}] of [["PING", { type: 1 }], ["正常", command], ["日本語の名前", { ...command, data: { name: "登録" } }], ["日が浅い", command, { joined: NOW - DAY }], ["参加日時が不明", command, { joined: null }],
  ["日が浅くても 0 日の設定", command, { joined: NOW, days: 0 }], ["API の名前が無い", command, { username: null }], ["名前がどこにも無い", { ...command, member: { user: { id: id(9) } } }, { username: null }],
  ["期限まで 29.5 分", command, { ttl: 29.5 * 60_000 }], ["期限まで 10 秒", command, { ttl: 10_000 }], ["連携済み", command, { linked: true }], ["参加していない", command, { member: false }],
  ["Discord に聞けない", command, { memberError: true }], ["発行の失敗", command, { issueError: true }], ["知らせの失敗", command, { notifyError: true }], ["別のコマンド", { ...command, data: { name: "x" } }], ["コマンド名なし", { ...command, data: undefined }],
  ["別の種類", { type: 3 }], ["別のサーバー", { ...command, guild_id: id(4) }], ["DM", { type: 2, data: { name: "register" }, user: { id: id(9) } }], ["本人なし", { ...command, member: {} }], ["null", null], ["数", 5], ["配列", []]]) {
  const calls = { issued: null, notices: [] };
  const reply = await handleVobInteraction(input, {
    config: { ...enabled, approvalWindowDays: state.days ?? 7 }, now: () => new Date(NOW),
    isDiscordLinked: async () => state.linked ?? false,
    fetchGuildMember: async (user) => {
      if (state.memberError) throw new Error("down");
      return state.member === false ? null : { discordUserId: user, username: state.username === undefined ? "neko-api" : state.username, joinedAt: state.joined === null ? null : new Date(state.joined ?? NOW - 30 * DAY) };
    },
    issueToken: async (request) => { if (state.issueError) throw new Error("down"); calls.issued = request; return { token: "T".repeat(43), expiresAt: new Date(NOW + (state.ttl ?? 1_800_000)) }; },
    notifyAdmins: (notice) => { calls.notices.push(notice); if (state.notifyError) throw new Error("down"); },
  });
  interactions.push({ name, input: input === undefined ? null : input, state, reply, ...calls });
}

Object.assign(globalThis.deps, vobConfig, { CommandRegistrationError: commands.CommandRegistrationError });
const settings = await load("vob/discord-bot-settings-command.ts", "z, AppError, devError, CommandRegistrationError, MAX_APPROVAL_WINDOW_DAYS, parseVobConfig, PUBLIC_KEY_HEX, SNOWFLAKE, UUID");
const { botToken, ...withoutToken } = stored;
const long = "1".repeat(129);
const updates = [];
for (const payload of [stored, withoutToken, { ...stored, botToken: " " }, { ...stored, applicationId: "" }, { ...withoutToken, enabled: false, applicationId: "", publicKeyHex: null, guildId: null, organizationId: " ", adminChannelId: "" }, null, 5, [], "x", {},
  { ...stored, extra: 1 }, { ...stored, extra: 1, more: 2 }, { ...stored, extra: 1, guildId: "x" }, { ...stored, enabled: "true" }, { ...stored, enabled: null }, ...["applicationId", "publicKeyHex", "guildId", "organizationId", "adminChannelId", "approvalWindowDays", "enabled"]
    .map((key) => Object.fromEntries(Object.entries(stored).filter(([k]) => k !== key))), ...["applicationId", "publicKeyHex", "guildId", "organizationId", "adminChannelId"].flatMap((key) => [{ ...stored, [key]: "x" }, { ...stored, [key]: 5 }, { ...stored, [key]: long }]),
  { ...stored, botToken: null }, { ...stored, botToken: "t".repeat(257) }, { ...stored, applicationId: ` ${id(1)} ` }, { ...stored, approvalWindowDays: 0 }, { ...stored, approvalWindowDays: 90 }, { ...stored, approvalWindowDays: 91 }, { ...stored, approvalWindowDays: -1 },
  { ...stored, approvalWindowDays: 1.5 }, { ...stored, approvalWindowDays: "7" }, { ...stored, approvalWindowDays: null }, { ...stored, approvalWindowDays: 1e300 }]) {
  let saved = null;
  const result = await outcome(() => settings.discordBotSettingsCommand("admin", "update", payload, { requireAdmin: async () => {}, load: async () => ({ ...stored, botToken: null }), save: async (_, next) => { saved = { botToken: null, ...next }; return "ok"; } }));
  updates.push({ payload, saved, ...result });
}
const registration = network([200, [{ name: "register" }, { name: "" }, {}]]);
await commands.registerGuildCommands({ applicationId: id(1), botToken: "vob-bot", guildId: id(2) }, registration.fetchImpl);

print("notify_vob_samples", "notify_vob_samples.mjs", "login-notification", { now: NOW, frontendUrl: config.frontendUrl, messages, verification: alerts.renderVerificationMessage("012345"), backoff, dms, configs, approvals, signatures, sanitized, noticeTexts, members,
  config: enabled, interactions, updates, registration: registration.sent[0] });
