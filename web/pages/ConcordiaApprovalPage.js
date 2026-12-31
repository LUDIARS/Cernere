import { Fragment, jsx, jsxs } from "/vendor/jsx.js";
import { useEffect, useRef, useState } from "/vendor/react.js";
import { Navigate } from "/vendor/router.js";
import { useAuth } from "../contexts/AuthContext.js";
import { getAccessToken } from "../lib/browser-token-store.js";
import { startAuthentication } from "../lib/webauthn.js";
import { acknowledged, configured, matches } from "../lib/concordia-approval.js";
import { site, receiver } from "/owner-config.js";
const path = "/settings/concordia-approval";
function allowedWindow() {
  return configured(receiver, site) && receiver !== location.origin && location.protocol === "https:" && location.href === location.origin + path && self === top && !!window.opener && !window.opener.closed;
}
async function request(step, phase, body, signal) {
  const session = getAccessToken();
  if (!session || !allowedWindow()) throw new Error();
  const response = await fetch("/api/auth/action/concordia-" + step + "-" + phase, {
    method: "POST",
    mode: "same-origin",
    redirect: "error",
    cache: "no-store",
    referrerPolicy: "no-referrer",
    headers: { Authorization: "Bearer " + session, "Content-Type": "application/json" },
    body: JSON.stringify(body),
    signal
  });
  if (response.status !== 200 || getAccessToken() !== session) throw new Error();
  return await response.json();
}
function confirmation(port, id, signal, step) {
  return new Promise((resolve, reject) => {
    const fail = () => finish(false);
    const timer = window.setTimeout(fail, 15e3);
    function finish(ok) {
      clearTimeout(timer);
      port.onmessage = null;
      port.onmessageerror = null;
      signal.removeEventListener("abort", fail);
      if (ok) resolve();
      else reject(new Error());
    }
    port.onmessage = ({ data }) => finish(acknowledged(data, id, site, step));
    port.onmessageerror = fail;
    signal.addEventListener("abort", fail, { once: true });
    if (signal.aborted) fail();
  });
}
function OwnerSteps() {
  const [state, setState] = useState("connecting");
  const [busy, setBusy] = useState(false);
  const channel = useRef(null);
  const lifetime = useRef(null);
  const running = useRef(false);
  const deadline = useRef(0);
  useEffect(() => {
    const ctrl = new AbortController();
    lifetime.current = ctrl;
    function close() {
      ctrl.abort();
      channel.current?.close();
      channel.current = null;
    }
    const start = window.setTimeout(async () => {
      if (!allowedWindow()) {
        setState("stopped");
        return;
      }
      const { port1, port2 } = new MessageChannel();
      channel.current = port1;
      const id = crypto.randomUUID();
      try {
        window.opener.postMessage({ type: "cernere.concordia.connect", id, site }, receiver, [port2]);
        await confirmation(port1, id, ctrl.signal);
        if (!ctrl.signal.aborted) setState("authorize");
      } catch {
        close();
        setState("stopped");
      }
    }, 0);
    window.addEventListener("pagehide", close);
    return () => {
      clearTimeout(start);
      window.removeEventListener("pagehide", close);
      close();
    };
  }, []);
  async function approve(step2) {
    const port = channel.current, ctrl = lifetime.current, session = getAccessToken();
    if (running.current || !port || !ctrl || ctrl.signal.aborted || !session) return;
    running.current = true;
    setBusy(true);
    let sent = false;
    try {
      const current = () => allowedWindow() && !ctrl.signal.aborted && getAccessToken() === session && (step2 === "authorize" || Date.now() < deadline.current);
      if (!current()) throw new Error();
      const begin = await request(step2, "begin", {}, ctrl.signal);
      if (!current() || !matches(begin.target, step2, site) || begin.options.userVerification !== "required") throw new Error();
      const response = await startAuthentication({ optionsJSON: begin.options });
      if (!current()) throw new Error();
      const grant = await request(step2, "finish", { ceremonyId: begin.ceremonyId, response }, ctrl.signal);
      const expires = Date.parse(grant.expiresAt);
      if (!current() || !grant.jti || !grant.token.startsWith("v4.public.") || !(expires > Date.now())) throw new Error();
      const status = await request(step2, "status", { jti: grant.jti }, ctrl.signal);
      if (!current() || status.active !== true || status.jti !== grant.jti || expires <= Date.now()) throw new Error();
      const id = crypto.randomUUID();
      port.postMessage({ type: "cernere.concordia.grant", site, id, op: step2 + "-concordia-mode", token: grant.token });
      sent = true;
      await confirmation(port, id, ctrl.signal, step2);
      if (step2 === "authorize") {
        deadline.current = expires;
        if (!current() || Date.now() >= expires) throw new Error();
        setState("bind");
      } else {
        port.close();
        setState("complete");
      }
    } catch {
      port.close();
      setState(sent ? "unknown" : "stopped");
    } finally {
      running.current = false;
      setBusy(false);
    }
  }
  const step = state === "authorize" || state === "bind" ? state : null;
  return jsxs(Fragment, { children: [
    jsx("h1", { children: "Concordia の初回設定" }),
    jsxs("p", { children: [
      "拠点 ",
      jsx("strong", { children: site }),
      " ・ 設定値 ",
      jsx("strong", { children: "org" })
    ] }),
    jsxs("p", { children: [
      "受け渡し先 ",
      jsx("bdi", { children: receiver })
    ] }),
    jsx("p", { role: "status", children: busy ? "本人確認と受理結果を確認中です。" : {
      connecting: "本人用の管理画面と接続しています。",
      authorize: "1 / 2　この拠点で初回設定を許可します。値の保存は次の操作です。",
      bind: "2 / 2　許可を確認しました。CONCORDIA_MODE に org を保存します。親の設定はローカル優先になります。",
      complete: "保存を確認しました。サービスは自動起動しません。",
      stopped: "手続きを停止しました。管理画面で現在の状態を確認してください。",
      unknown: "受理結果を確認できません。再送せず、管理画面の監査記録を確認してください。"
    }[state] }),
    step && jsx("button", { type: "button", disabled: busy, onClick: (event) => {
      if (event.isTrusted) void approve(step);
    }, children: step === "authorize" ? "パスキーで初回設定を許可" : "パスキーで org を保存" }),
    jsx("button", { type: "button", onClick: () => window.close(), children: "閉じる" })
  ] });
}
function ConcordiaApprovalPage() {
  const { user } = useAuth();
  if (!allowedWindow()) return jsx("p", { role: "alert", children: "本人用の管理画面から開いてください。" });
  if (!user) return jsx(Navigate, { to: "/login?redirect=" + encodeURIComponent(path), replace: true });
  return jsx("main", { className: "concordia-approval", children: user.role === "admin" ? jsx(OwnerSteps, {}, user.id) : jsx("p", { role: "alert", children: "この操作を行う権限がありません。" }) });
}
export {
  ConcordiaApprovalPage
};
