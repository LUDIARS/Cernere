// 「端末とログイン」と、はじめの設定の動き: パスキーの追加、別の端末の追加、リカバリー QR。
// Domain: web-frontend
import { find, make } from "./page.js";
import { qrDataUrl } from "./qr.js";
import { drawRecoveryQr, readRecoveryQr } from "./recovery-qr.js";
import { call, rememberPasskey } from "./session.js";
import { prove, startRegistration, wasCancelled } from "./webauthn.js";

const POLL_MS = 3000;
const passkey = (action, body, proof) => call(`/api/auth/passkey/${action}`, body, { proof });

export function attach(root, { reload, notice }) {
  /** 失敗を見せ、動いている間は押せなくする。 */
  const run = async (button, work) => {
    button.disabled = true;
    try {
      await work();
    } catch (error) {
      notice(wasCancelled(error) ? "確認が終わらなかったため、何も変えていません。" : error.message);
    } finally {
      button.disabled = false;
    }
  };

  // ── この端末のパスキーを追加 ──
  const add = find("[data-add-passkey]", root);
  add?.addEventListener("submit", (event) => {
    event.preventDefault();
    void run(find("button", add), async () => {
      const owner = add.dataset.addPasskey; // すでにパスキーがある人は、先に今のパスキーで確かめる
      const options = await passkey("register-begin", {}, owner ? await prove("passkey.register", owner) : undefined);
      const response = await startRegistration({ optionsJSON: options });
      await passkey("register-finish", { response, nickname: new FormData(add).get("nickname").trim() || null });
      rememberPasskey();
      await reload();
    });
  });

  // ── リカバリー QR ──
  const issue = find("[data-issue-recovery]", root);
  issue?.addEventListener("click", () => run(issue, async () => {
    const owner = issue.dataset.issueRecovery;
    const { code, issuedAt } = await passkey("recovery-code-issue", {}, owner ? await prove("recovery_code.issue", owner) : undefined);
    const picture = await drawRecoveryQr(code, issuedAt);
    const checked = make("p", { className: "note" });
    checked.setAttribute("role", "status");
    const file = make("input", { type: "file", accept: "image/*" });
    file.addEventListener("change", async () => {
      const same = await readRecoveryQr(file.files[0]).catch(() => null) === code;
      checked.textContent = same ? "保存した画像から読み取れました。" : "この画像からは、今の QR を読み取れません。もう一度ダウンロードしてください。";
    });
    find("[data-recovery-qr]", root).replaceChildren(
      make("img", { src: picture, alt: "リカバリー QR", className: "qr-sheet" }),
      make("div", { className: "actions" }, make("a", { href: picture, download: `cernere-recovery-${issuedAt.slice(0, 10)}.png`, className: "button primary", textContent: "画像をダウンロード" })),
      make("p", { className: "note", textContent: "この画面を離れると、同じ QR はもう出せません。" }),
      make("label", {}, "保存できたか確かめる (任意)。保存した画像を選んでください", file), checked);
    issue.hidden = true;
  }));
  const cancel = find("[data-cancel-recovery]", root);
  cancel?.addEventListener("click", () => run(cancel, async () => {
    const requestId = cancel.dataset.cancelRecovery;
    await passkey("recovery-request-cancel", { requestId }, await prove("recovery_request.cancel", requestId));
    await reload();
  }));

  // ── 別の端末を追加 ──
  const panel = find("[data-pairing]", root);
  if (!panel) return;
  const start = find("[data-pairing-start]", panel), picture = find("[data-pairing-qr]", panel), form = find("[data-pairing-approve]", panel), status = find("[data-pairing-status]", panel);
  let pairing = null, timer = 0;

  /** QR を出していない所まで戻す。text は、そうなった理由。 */
  const stop = (text) => {
    clearTimeout(timer);
    pairing = null;
    picture.replaceChildren();
    form.hidden = true;
    form.reset();
    start.hidden = false;
    start.textContent = "QR を出し直す";
    status.textContent = text;
  };
  const watch = async () => {
    if (!panel.isConnected || !pairing) return;
    const state = await passkey("device-pairing-status", { pairingId: pairing.pairingId }).catch((error) => ({ failure: error }));
    if (state.failure?.status >= 400 && state.failure.status < 500) stop(state.failure.message);
    else if (state.state === "candidate") {
      pairing = state;
      picture.replaceChildren();
      find("[data-pairing-device]", form).textContent = state.candidateLabel ?? "別の端末";
      form.hidden = false;
      status.textContent = "";
      form.elements.code.focus();
    } else if (state.state === "approved") stop("追加しました。追加した端末でログインできます。");
    else if (state.state === "expired" || state.state === "rejected") stop("QR の期限が切れました。出し直してください。");
    else timer = setTimeout(watch, POLL_MS);
  };
  start.addEventListener("click", () => run(start, async () => {
    pairing = await passkey("device-link", {});
    picture.replaceChildren(make("img", { src: qrDataUrl(pairing.url, { width: 240, margin: 1 }), alt: "別の端末で読み取る QR コード", width: 240, height: 240 }));
    status.textContent = "追加する端末で読み取るのを待っています…";
    start.hidden = true;
    timer = setTimeout(watch, POLL_MS);
  }));
  form.addEventListener("submit", (event) => {
    event.preventDefault();
    void run(find("button.primary", form), async () => {
      try {
        const matchCode = form.elements.code.value;
        await passkey("device-pairing-approve", { pairingId: pairing.pairingId, matchCode }, await prove("passkey.pairing_approve", pairing.approvalResource));
        stop("追加しました。追加した端末でログインできます。");
      } catch (error) {
        if (error.code === "pairing_match_locked") stop("番号が続けて違ったため、止めました。");
        throw error;
      }
    });
  });
  const reject = find("[data-pairing-reject]", form);
  reject.addEventListener("click", () => run(reject, async () => {
    await passkey("device-pairing-reject", { pairingId: pairing.pairingId });
    stop("拒否しました。");
  }));
}
