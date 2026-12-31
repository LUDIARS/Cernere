// 別の端末の追加で、QR を読んだ側。パスキーを作るだけで、ここではログインしない。元の端末が承認して初めて使える。
// Domain: web-frontend
import { find, showError } from "./page.js";
import { call, rememberPasskey } from "./session.js";
import { startRegistration, wasCancelled } from "./webauthn.js";

const post = (action, body) => call(`/api/auth/passkey/${action}`, body, { guest: true });
const token = new URLSearchParams(location.hash.slice(1)).get("t");
history.replaceState(null, "", location.pathname); // QR の値を、履歴に残さない
const status = find("[data-status]"), ask = find("[data-ask]");

async function begin() {
  if (!token) throw new Error("QR コードの読み取り結果が見つかりません。元の端末で QR を出し直して、もう一度読み取ってください。");
  const { account, options, ceremonyId } = await post("device-register-begin", { token });
  find("[data-account]").textContent = account.label;
  status.textContent = "";
  ask.hidden = false;
  find("[data-decline]").addEventListener("click", () => {
    ask.hidden = true;
    status.textContent = "追加しませんでした。この画面は閉じてかまいません。";
  });
  const accept = find("[data-accept]");
  accept.addEventListener("click", async () => {
    accept.disabled = true;
    showError("");
    try {
      const { matchCode } = await post("device-register-finish", { ceremonyId, response: await startRegistration({ optionsJSON: options }) });
      rememberPasskey();
      ask.hidden = true;
      find("[data-code]").textContent = matchCode;
      find("[data-match]").hidden = false;
    } catch (error) {
      showError(wasCancelled(error) ? "パスキーの作成が終わりませんでした。もう一度お試しください。" : error.message);
      accept.disabled = false;
    }
  });
}
begin().catch((error) => {
  status.textContent = "";
  showError(error.message);
});
