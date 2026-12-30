// Run with Node 24 from frontend/ using node --test tests/concordia-approval.test.mjs
import { test } from "node:test";
import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { acknowledged, configured, matches } from "../src/lib/concordia-approval.ts";

const site = "fixture";
const receiver = "https://127.0.0.1:4443";

test("receiver is a fixed, canonical HTTPS loopback origin and site", () => {
  assert.ok(configured(receiver, site));
  for (const other of ["", "http://127.0.0.1:4443", "https://other.invalid:4443",
      receiver + "/", receiver + "?site=other", receiver + "@other.invalid", "https://127.0.0.1:99999"])
    assert.equal(configured(other, site), false);
  for (const other of ["", "*", "A", "a".repeat(97)]) assert.equal(configured(receiver, other), false);
});

test("only the exact display target may prompt for WebAuthn", () => {
  const target = { iss: "cernere", aud: "excubitor", kind: "settings", sub: "owner",
    scope: ["vault:manage"], service: "concordia", site, action: "authorize-concordia-mode",
    key: "CONCORDIA_MODE", valueSha256: createHash("sha256").update("org").digest("hex") };
  assert.ok(matches(target, "authorize", site));
  assert.equal(matches(target, "bind", site), false);
  for (const name of Object.keys(target)) assert.equal(matches({ ...target, [name]: "other" }, "authorize", site), false);
  assert.equal(matches({ ...target, scope: [...target.scope, "more"] }, "authorize", site), false);
  assert.ok(matches({ ...target, action: "bind-concordia-mode" }, "bind", site));
});

test("a reply must acknowledge the same request, site, stage and outcome", () => {
  const ready = { id: "r1", type: "ready", site };
  const ok = { ...ready, type: "result", status: 200, op: "authorize-concordia-mode", result: { authorized: true } };
  assert.ok(acknowledged(ready, "r1", site));
  assert.ok(acknowledged(ok, "r1", site, "authorize"));
  assert.equal(acknowledged(ok, "r1", site, "bind"), false);
  for (const bad of [null, ready, { ...ok, status: 403 }, { ...ok, result: { authorized: "true" } },
      { ...ok, id: "old" }, { ...ok, site: "other" }])
    assert.equal(acknowledged(bad, "r1", site, "authorize"), false);
  const bound = { ...ok, op: "bind-concordia-mode", result: { saved: true, bound: true } };
  assert.ok(acknowledged(bound, "r1", site, "bind"));
  assert.equal(acknowledged({ ...bound, result: { saved: true } }, "r1", site, "bind"), false);
});
