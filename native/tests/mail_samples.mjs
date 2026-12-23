// Node 24. Only run the message builders. Do not initialize Redis, AWS or the application config.
import { readFileSync } from "node:fs";
import assert from "node:assert/strict";
const read = file => readFileSync(new URL("../../server/src/" + file, import.meta.url), "utf8");
const alerts = read("notify/alert-message.ts");
const start = alerts.indexOf("export function renderVerificationMessage");
assert(start >= 0);
const render = alerts.slice(start, alerts.indexOf("\n}", start) + 2)
  .replace("(code: string): AlertMessage", "(code)");
const {renderVerificationMessage} = await import("data:text/javascript," + encodeURIComponent(render));
const mfa = read("auth/mfa-mail.ts");
const call = mfa.match(/await sendMail\((\{ to: email,[\s\S]*?\})\);/);
assert(call);
const {build} = await import("data:text/javascript," + encodeURIComponent("export const build=(email,code)=>(" + call[1] + ");"));
const alert = renderVerificationMessage("012345");
const message = build("mona@example.com", "012345");
console.log("#pragma once");
for (const [name, value] of Object.entries({alert_subject:alert.subject, alert_body:alert.body, mfa_subject:message.subject, mfa_body:message.text})) {
  console.log("inline constexpr char sample_" + name + "[] = " + JSON.stringify(value) + ";");
}
