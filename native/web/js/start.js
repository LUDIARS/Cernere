// 新しく始める。この端末にパスキーを作り終えたときに、アカウントができる。開いただけ、名前を入れただけでは何も作らない。
// Domain: web-frontend
import { finishThroughChain } from "./chain.js";
import { during, find, showError } from "./page.js";
import { call, keepSession, localAddress, loginAddress, rememberPasskey, send, storedUser } from "./session.js";
import { startRegistration, wasCancelled } from "./webauthn.js";

const params = new URLSearchParams(location.search), back = localAddress(params.get("return"));
/** V.O.B の Discord で受け取ったリンクの値。形が違えば無いものとして扱う (サーバも確かめる)。 */
const invitation = /^[A-Za-z0-9_-]{20,200}$/.test(params.get("vob") ?? "") ? params.get("vob") : null;
const LINK_REFUSED = "登録リンクが使えなくなりました (期限切れ・使用済み・サーバー未参加・連携済み)。アカウントは作られていません。V.O.B の Discord でもう一度 /登録 を実行してください。";

find("[data-back]").href = loginAddress(back);
find("[data-from-vob]").hidden = !invitation;
find("[data-needs-approval]").hidden = !!invitation;

// Only the browser holding the WebAuthn response computes this fingerprint.
// Neither the response nor the raw signup identifier is sent to the operator.
async function confirmOwner(signupId, response) {
  const data = response.response;
  const bytes = new TextEncoder().encode(`cernere:first-admin:v1.${signupId}.${data.clientDataJSON}.${data.attestationObject}`);
  const hash = new Uint8Array(await crypto.subtle.digest("SHA-256", bytes));
  const panel = find("[data-first-admin]");
  const fingerprint = find("[data-registration-digest]");
  const resume = find("[data-continue-owner]");
  fingerprint.textContent = Array.from(hash, (byte) => byte.toString(16).padStart(2, "0")).join("");
  panel.hidden = false;
  find("[data-needs-approval]").hidden = true;
  resume.focus();
  try {
    await new Promise((resolve, reject) => {
      const timeout = setTimeout(() => {
        resume.onclick = null;
        reject(new Error("承認の待ち時間が過ぎました。登録をやり直してください。"));
      }, 120000);
      resume.onclick = () => { clearTimeout(timeout); resume.onclick = null; resolve(); };
    });
  } finally {
    panel.hidden = true;
    fingerprint.textContent = "";
  }
}

async function begin(name) {
  const { options, signupId, ownerSetup } = await call("/api/auth/passkey/signup-begin", {}, { guest: true });
  if (ownerSetup && (invitation || window.top !== window)) throw new Error("初回設定は本人が直接登録画面を開いてください。");
  const response = await startRegistration({ optionsJSON: options });
  if (ownerSetup) await confirmOwner(signupId, response);
  const made = invitation
    ? await finishThroughChain({ signupId, response, vobToken: invitation })
    : await call("/api/auth/passkey/signup-finish", { signupId, response }, { guest: true });
  rememberPasskey();
  keepSession(made);
  // 名前はアカウントができてから保存する。保存できなかったときは、次の画面でもう一度聞く。
  await send("/screen/profile", { method: "POST", headers: { "Content-Type": "application/x-www-form-urlencoded" }, body: new URLSearchParams({ do: "name", displayName: name }) }).catch(() => {});
  location.assign(`/onboarding?${new URLSearchParams({ return: back })}`);
}

const form = find("[data-signup]");
form.addEventListener("submit", (event) => {
  event.preventDefault();
  const name = form.elements.name.value.trim();
  if (!name || form.querySelector("button").disabled) return;
  void during(form.querySelectorAll("button"), async () => {
    await begin(name).catch((error) => {
      if (wasCancelled(error)) throw new Error("パスキーの作成が終わりませんでした。アカウントは作られていません。もう一度「はじめる」を押してください。");
      throw error.code === "vob_token_invalid" ? new Error(LINK_REFUSED) : error;
    });
  }, showError);
});

// もう始めている人には、要らない画面。
if (storedUser() && (await send("/api/auth/me").catch(() => null))?.ok) location.replace(back);
