// Domain: authentication
// Only the operator-pinned, authenticated loopback UI may receive a grant.
// Neither a URL parameter nor a message from a caller can choose a destination.
import { useEffect, useRef, useState } from "react";
import { Navigate } from "react-router-dom";
import { useAuth } from "../contexts/AuthContext";
import { getAccessToken } from "../lib/browser-token-store";
import { startAuthentication, type PublicKeyCredentialRequestOptionsJSON } from "../lib/webauthn";

import { acknowledged, configured, matches, type Step } from "../lib/concordia-approval";
type State = Step | "connecting" | "complete" | "stopped" | "unknown";
interface Begin {
  ceremonyId: string;
  options: PublicKeyCredentialRequestOptionsJSON;
  target: Record<string, unknown>;
}
interface Grant { token: string; jti: string; expiresAt: string }
const site: string = import.meta.env.VITE_CONCORDIA_OWNER_SITE ?? "";
const receiver: string = import.meta.env.VITE_CONCORDIA_OWNER_ORIGIN ?? "";
const path = "/settings/concordia-approval";

function allowedWindow(): boolean {
  return configured(receiver, site) && receiver !== location.origin &&
    location.protocol === "https:" && location.href === location.origin + path &&
    self === top && !!window.opener && !window.opener.closed;
}

async function request<T>(step: Step, phase: "begin" | "finish" | "status", body: object, signal: AbortSignal) {
  const session = getAccessToken();
  if (!session || !allowedWindow()) throw new Error();
  const response = await fetch("/api/auth/action/concordia-" + step + "-" + phase, {
    method: "POST", mode: "same-origin", redirect: "error", cache: "no-store", referrerPolicy: "no-referrer",
    headers: { Authorization: "Bearer " + session, "Content-Type": "application/json" },
    body: JSON.stringify(body), signal,
  });
  if (response.status !== 200 || getAccessToken() !== session) throw new Error();
  return await response.json() as T;
}

function confirmation(port: MessagePort, id: string, signal: AbortSignal, step?: Step) {
  return new Promise<void>((resolve, reject) => {
    const fail = () => finish(false);
    const timer = window.setTimeout(fail, 15000);
    function finish(ok: boolean) {
      clearTimeout(timer);
      port.onmessage = null;
      port.onmessageerror = null;
      signal.removeEventListener("abort", fail);
      if (ok) resolve(); else reject(new Error());
    }
    port.onmessage = ({ data }) => finish(acknowledged(data, id, site, step));
    port.onmessageerror = fail;
    signal.addEventListener("abort", fail, { once: true });
    if (signal.aborted) fail();
  });
}

function OwnerSteps() {
  const [state, setState] = useState<State>("connecting");
  const [busy, setBusy] = useState(false);
  const channel = useRef<MessagePort | null>(null);
  const lifetime = useRef<AbortController | null>(null);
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
      if (!allowedWindow()) { setState("stopped"); return; }
      const { port1, port2 } = new MessageChannel();
      channel.current = port1;
      const id = crypto.randomUUID();
      try {
        window.opener.postMessage({ type: "cernere.concordia.connect", id, site }, receiver, [port2]);
        await confirmation(port1, id, ctrl.signal);
        if (!ctrl.signal.aborted) setState("authorize");
      } catch { close(); setState("stopped"); }
    }, 0);
    window.addEventListener("pagehide", close);
    return () => { clearTimeout(start); window.removeEventListener("pagehide", close); close(); };
  }, []);

  async function approve(step: Step) {
    const port = channel.current, ctrl = lifetime.current, session = getAccessToken();
    if (running.current || !port || !ctrl || ctrl.signal.aborted || !session) return;
    running.current = true;
    setBusy(true);
    let sent = false;
    try {
      const current = () => allowedWindow() && !ctrl.signal.aborted && getAccessToken() === session &&
        (step === "authorize" || Date.now() < deadline.current);
      if (!current()) throw new Error();
      const begin = await request<Begin>(step, "begin", {}, ctrl.signal);
      if (!current() || !matches(begin.target, step, site) || begin.options.userVerification !== "required") throw new Error();
      const response = await startAuthentication({ optionsJSON: begin.options });
      if (!current()) throw new Error();
      const grant = await request<Grant>(step, "finish", { ceremonyId: begin.ceremonyId, response }, ctrl.signal);
      const expires = Date.parse(grant.expiresAt);
      if (!current() || !grant.jti || !grant.token.startsWith("v4.public.") || !(expires > Date.now())) throw new Error();
      const status = await request<{ active: boolean; jti: string }>(step, "status", { jti: grant.jti }, ctrl.signal);
      if (!current() || status.active !== true || status.jti !== grant.jti || expires <= Date.now()) throw new Error();
      const id = crypto.randomUUID();
      port.postMessage({ type: "cernere.concordia.grant", site, id, op: step + "-concordia-mode", token: grant.token });
      sent = true;
      await confirmation(port, id, ctrl.signal, step);
      if (step === "authorize") {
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
  return <>
    <h1>Concordia の初回設定</h1>
    <p>拠点 <strong>{site}</strong> ・ 設定値 <strong>org</strong></p>
    <p>受け渡し先 <bdi>{receiver}</bdi></p>
    <p role="status">{busy ? "本人確認と受理結果を確認中です。" : {
      connecting: "本人用の管理画面と接続しています。",
      authorize: "1 / 2　この拠点で初回設定を許可します。値の保存は次の操作です。",
      bind: "2 / 2　許可を確認しました。CONCORDIA_MODE に org を保存します。親の設定はローカル優先になります。",
      complete: "保存を確認しました。サービスは自動起動しません。",
      stopped: "手続きを停止しました。管理画面で現在の状態を確認してください。",
      unknown: "受理結果を確認できません。再送せず、管理画面の監査記録を確認してください。",
    }[state]}</p>
    {step && <button type="button" disabled={busy} onClick={event => { if (event.isTrusted) void approve(step); }}>
      {step === "authorize" ? "パスキーで初回設定を許可" : "パスキーで org を保存"}
    </button>}
    <button type="button" onClick={() => window.close()}>閉じる</button>
  </>;
}

export function ConcordiaApprovalPage() {
  const { user } = useAuth();
  if (!allowedWindow()) return <p role="alert">本人用の管理画面から開いてください。</p>;
  if (!user) return <Navigate to={"/login?redirect=" + encodeURIComponent(path)} replace />;
  return <main className="concordia-approval">
    {user.role === "admin" ? <OwnerSteps key={user.id} /> : <p role="alert">この操作を行う権限がありません。</p>}
  </main>;
}
