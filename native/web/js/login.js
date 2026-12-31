// ログインの画面。Cernere 自身へのログイン (/login) と、ほかのサービスのためのログイン (/composite/login)。
// 認証器の画面は、ボタンを押したときにだけ開く。
// Domain: web-frontend
import { newDeviceKey, savedDevice, saveDevice, signWithDevice } from "./device-key.js";
import { find } from "./page.js";
import { accessToken, call, keepSession, localAddress, rememberPasskey, send, storedUser } from "./session.js";
import { allowed, deliver, policy, serviceRequest, target, targetMode } from "./service-target.js";
import { browserSupportsWebAuthn, startAuthentication, wasCancelled } from "./webauthn.js";

const page = find("[data-login-page]"), own = page.dataset.loginPage === "self";
const status = find("[data-status]"), remember = find("[data-remember]");
const back = own ? localAddress(new URLSearchParams(location.search).get("redirect")) : location.pathname + location.search;
const never = () => new Promise(() => {}); // 別の画面へ移るので、続きは無い

/** 確認の値は、この文書の中だけに持つ (RFC 7636 S256)。 */
async function ownChallenge() {
  const base64url = (bytes) => btoa(String.fromCharCode(...bytes)).replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
  const verifier = base64url(crypto.getRandomValues(new Uint8Array(32)));
  return { verifier, challenge: base64url(new Uint8Array(await crypto.subtle.digest("SHA-256", new TextEncoder().encode(verifier)))) };
}

/** サービスの権限の確認が要るなら、この窓のまま確認の画面へ移る。 */
const askConsent = (error) => {
  const url = error.data?.consentUrl;
  if (error.status !== 403 || !url) throw error;
  location.assign(url);
  return never();
};

/** パスキーで確かめ、結果と引き換える符号を受け取る。phone なら、別の端末のパスキー (QR) を先に出させる。 */
async function withPasskey(request, phone) {
  if (!browserSupportsWebAuthn()) throw new Error("このブラウザはパスキーに対応していません。");
  const begun = await call("/api/auth/passkey/composite-login-begin", request, { guest: true });
  const response = await startAuthentication({ optionsJSON: { ...begun.options, ...(phone ? { hints: ["hybrid"] } : {}) } });
  return call("/api/auth/passkey/composite-login-finish", { ...request, challengeOwner: begun.challengeOwner, response }, { guest: true }).catch(askConsent);
}

async function loginToCernere(phone) {
  const { verifier, challenge } = await ownChallenge();
  const { authCode } = await withPasskey({ code_challenge: challenge }, phone);
  keepSession(await call("/api/auth/exchange/self", { code: authCode, code_verifier: verifier }, { guest: true }));
  if (!phone) rememberPasskey();
  location.href = back;
  return never();
}

/** すでに Cernere にログインしていれば、パスキーを聞かずに符号を受け取る。受け取れなければ null。 */
async function fromSession(request) {
  if (!storedUser()) return null;
  await send("/api/auth/me").catch(() => {}); // 期限が切れていれば、ここで更新される
  if (!accessToken()) return null;
  return call("/api/auth/composite-session-code", request).then(({ authCode }) => authCode, (error) => {
    if (error.code === "approval_required") throw new Error("Cernere の利用の許可を待っています。Cernere の「利用の許可」の画面から申請し、許可されてからもう一度開いてください。");
    return error.code === "consent_required" ? askConsent(error) : null;
  });
}

async function fromRegisteredDevice(request) {
  const device = await savedDevice(request.client_id);
  if (!device) throw new Error("このブラウザはまだ登録されていません。パスキーでログインしてください。");
  const base = { ...request, deviceId: device.deviceId };
  const { challenge } = await call("/api/auth/passkey/device-proof-begin", base, { guest: true });
  const answer = { ...base, challenge, signature: await signWithDevice(device, challenge) };
  return (await call("/api/auth/passkey/device-proof-finish", answer, { guest: true }).catch(askConsent)).authCode;
}

async function loginToService(choice) {
  const asked = serviceRequest();
  if (!asked || !target) throw new Error("サービスのログイン要求が不完全です。元の画面からやり直してください。");
  if (!allowed(target, (await policy()).origins)) throw new Error("許可されていない送信先です。この画面は安全に続行できません。");
  const request = { ...asked, target, targetMode }, register = remember.checked && !asked.code_audience;
  if (choice === "registered") return deliver(await fromRegisteredDevice(request));
  const known = choice === "passkey" && !register ? await fromSession(request) : null;
  if (known) return deliver(known);
  const key = register ? await newDeviceKey() : null;
  const { authCode, deviceId } = await withPasskey({ ...request, ...(key ? { devicePublicKey: key.publicKey } : {}) }, choice === "phone");
  if (key) {
    if (!deviceId) throw new Error("端末を登録できませんでした。");
    await saveDevice(asked.client_id, { deviceId, key: key.key });
  }
  return deliver(authCode);
}

const buttons = page.querySelectorAll("button");
page.addEventListener("click", async ({ target: clicked }) => {
  const button = clicked.closest("button");
  if (button?.matches("[data-start]")) {
    location.assign(`/start?${new URLSearchParams({ return: back })}`);
    return;
  }
  const choice = button?.dataset.login;
  if (!choice) return;
  for (const one of buttons) one.disabled = true;
  status.textContent = "認証を進めています…";
  try {
    await (own ? loginToCernere(choice === "phone") : loginToService(choice));
    status.textContent = "ログインしました。";
  } catch (error) {
    status.textContent = wasCancelled(error) ? "ログインは完了していません。もう一度お試しください。" : error.message;
  }
  for (const one of buttons) one.disabled = false;
});

find("[data-recover]").href = `/recover?${new URLSearchParams({ return: back })}`;

// 端末を登録するときは、この端末のパスキーで確かめる。
const used = !find("[data-returning]").hidden;
remember.addEventListener("change", () => {
  find("[data-returning]").hidden = !(used || remember.checked);
  find("[data-first]").hidden = used || remember.checked;
});

if (own) {
  // ログインが生きていれば、画面を出す必要が無い。
  if (storedUser() && (await send("/api/auth/me").catch(() => null))?.ok) location.replace(back);
} else {
  const asked = serviceRequest();
  if (asked && !asked.code_audience && (await policy()).deviceProof) {
    const device = await savedDevice(asked.client_id).catch(() => null);
    find("[data-service-device]").hidden = false;
    find("[data-login=registered]").hidden = !device;
  }
}
