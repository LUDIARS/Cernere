// Concordia の初回設定の本人認可。運用者が固定した、同じ機械の本人用の管理画面にだけ、短命の認可を 1 回ずつ渡す。
// アドレスの値や、相手から届いた値で、渡す先を選ばない。認可は表示も記録もしない。
// Domain: web-frontend
import { find } from "./page.js";
import { accessToken } from "./session.js";
import { startAuthentication } from "./webauthn.js";

const ANSWER_MS = 15_000;
const ORG_SHA256 = "e87cb45c05ad389d58904ea398345c24b50f46c15d412d0f671e66b766247d39";
const WORDS = {
  authorize: "1 / 2　この拠点で初回設定を許可します。値の保存は次の操作です。",
  bind: "2 / 2　許可を確認しました。CONCORDIA_MODE に org を保存します。親の設定はローカル優先になります。",
  busy: "本人確認と受理結果を確認中です。",
  complete: "保存を確認しました。サービスは自動起動しません。",
  stopped: "手続きを停止しました。管理画面で現在の状態を確認してください。",
  unknown: "受理結果を確認できません。再送せず、管理画面の監査記録を確認してください。",
  elsewhere: "本人用の管理画面から開いてください。",
};
const BUTTONS = { authorize: "パスキーで初回設定を許可", bind: "パスキーで org を保存" };

/** サーバが署名する相手と操作が、この画面で見せているものと同じか。 */
const sameTarget = (target, step, site) => target.iss === "cernere" && target.aud === "excubitor" && target.kind === "settings" && target.sub === "owner"
  && Array.isArray(target.scope) && target.scope.length === 1 && target.scope[0] === "vault:manage"
  && target.service === "concordia" && target.site === site && target.action === `${step}-concordia-mode` && target.key === "CONCORDIA_MODE" && target.valueSha256 === ORG_SHA256;

/** 送った id への、受け取りの返事か。step が無ければ、つながった返事。 */
function accepted(message, id, site, step) {
  if (message?.id !== id || message.site !== site) return false;
  if (!step) return message.type === "ready";
  if (message.type !== "result" || message.op !== `${step}-concordia-mode` || message.status !== 200) return false;
  return step === "authorize" ? message.result?.authorized === true : message.result?.saved === true && message.result.bound === true;
}

export function attach(panel) {
  const { site, receiver } = panel.dataset;
  const status = find("[data-status]", panel), button = find("[data-approve]", panel);
  const life = new AbortController();
  let port = null, deadline = Infinity;

  const say = (state) => {
    status.textContent = WORDS[state];
    button.hidden = !(state in BUTTONS);
    button.textContent = BUTTONS[state] ?? "";
    button.dataset.approve = state;
  };
  const rightWindow = () => receiver !== location.origin && location.protocol === "https:" && !location.search && !location.hash && self === top && !!window.opener && !window.opener.closed;
  const close = () => {
    life.abort();
    port?.close();
    port = null;
  };
  find("[data-close]", panel).addEventListener("click", () => window.close());
  window.addEventListener("pagehide", close, { signal: life.signal });

  const answer = (id, step) => new Promise((resolve, reject) => {
    const finish = (good) => {
      clearTimeout(timer);
      port.onmessage = port.onmessageerror = null;
      life.signal.removeEventListener("abort", fail);
      if (good) resolve();
      else reject(new Error("not accepted"));
    };
    const fail = () => finish(false);
    const timer = setTimeout(fail, ANSWER_MS);
    port.onmessage = ({ data }) => finish(accepted(data, id, site, step));
    port.onmessageerror = fail;
    life.signal.addEventListener("abort", fail, { once: true });
  });

  async function approve(step) {
    const session = accessToken(), channel = port;
    let sent = false;
    /** 待っている間に、窓・ログイン・期限のどれかが変わっていれば止める。 */
    const still = (good = true) => {
      if (!good || !session || accessToken() !== session || life.signal.aborted || !rightWindow() || Date.now() >= deadline) throw new Error("changed");
    };
    const request = async (phase, body) => {
      still();
      const response = await fetch(`/api/auth/action/concordia-${step}-${phase}`, {
        method: "POST", mode: "same-origin", redirect: "error", cache: "no-store", referrerPolicy: "no-referrer", signal: life.signal,
        headers: { Authorization: `Bearer ${session}`, "Content-Type": "application/json" }, body: JSON.stringify(body),
      });
      still(response.status === 200);
      return response.json();
    };
    status.textContent = WORDS.busy;
    button.disabled = true;
    try {
      const begun = await request("begin", {});
      still(sameTarget(begun.target, step, site) && begun.options.userVerification === "required");
      const response = await startAuthentication({ optionsJSON: begun.options });
      const grant = await request("finish", { ceremonyId: begun.ceremonyId, response });
      const expires = Date.parse(grant.expiresAt);
      still(!!grant.jti && grant.token.startsWith("v4.public.") && expires > Date.now());
      const state = await request("status", { jti: grant.jti });
      still(state.active === true && state.jti === grant.jti && expires > Date.now());
      const id = crypto.randomUUID();
      channel.postMessage({ type: "cernere.concordia.grant", site, id, op: `${step}-concordia-mode`, token: grant.token });
      sent = true;
      await answer(id, step);
      if (step === "authorize") {
        deadline = expires;
        still();
        say("bind");
      } else {
        close();
        say("complete");
      }
    } catch {
      close();
      say(sent ? "unknown" : "stopped");
    } finally {
      button.disabled = false;
    }
  }
  button.addEventListener("click", (event) => { if (event.isTrusted && port) void approve(button.dataset.approve); });

  if (!rightWindow()) {
    say("elsewhere");
    return;
  }
  const channel = new MessageChannel(), id = crypto.randomUUID();
  port = channel.port1;
  window.opener.postMessage({ type: "cernere.concordia.connect", id, site }, receiver, [channel.port2]);
  answer(id).then(() => say("authorize"), () => {
    close();
    say("stopped");
  });
}
