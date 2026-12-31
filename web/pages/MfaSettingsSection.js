import { Fragment, jsx, jsxs } from "/vendor/jsx.js";
import { useCallback, useEffect, useRef, useState } from "/vendor/react.js";
import QRCode from "/vendor/qrcode.js";
import { mfaApi } from "../lib/mfa-api.js";
import { MfaAuthorization } from "./MfaAuthorization.js";
function MfaSettingsSection({ userId }) {
  const [status, setStatus] = useState(null);
  const [token, setToken] = useState("");
  const [setup, setSetup] = useState(null);
  const [qr, setQr] = useState("");
  const [emailPending, setEmailPending] = useState(false);
  const [code, setCode] = useState("");
  const [busy, setBusy] = useState(false);
  const [message, setMessage] = useState("");
  const generation = useRef(0);
  const clear = useCallback(() => {
    generation.current += 1;
    setToken("");
    setSetup(null);
    setQr("");
    setCode("");
    setEmailPending(false);
    setBusy(false);
  }, []);
  const reload = useCallback(async () => {
    const started = generation.current;
    try {
      const next = await mfaApi.status();
      if (generation.current === started) setStatus(next);
    } catch (error) {
      if (generation.current === started) {
        setStatus(null);
        setMessage(error instanceof Error ? error.message : "MFA 設定を取得できませんでした。");
      }
    }
  }, []);
  useEffect(() => {
    clear();
    void reload();
    return () => {
      generation.current += 1;
    };
  }, [reload, userId, clear]);
  useEffect(() => {
    if (!token) return;
    const timer = window.setTimeout(() => {
      clear();
      setMessage("本人確認の有効期限が切れました。もう一度確認してください。");
    }, 3e5);
    return () => window.clearTimeout(timer);
  }, [token, clear]);
  async function prepare(method) {
    const started = generation.current;
    setBusy(true);
    setMessage("");
    setCode("");
    try {
      if (method === "totp") {
        const result = await mfaApi.totpSetup(token);
        const image = await QRCode.toDataURL(result.provisioningUri, { width: 240, margin: 2 });
        if (generation.current !== started) return;
        setSetup(result);
        setQr(image);
        setEmailPending(false);
      } else {
        await mfaApi.emailSetup(token);
        if (generation.current !== started) return;
        setSetup(null);
        setQr("");
        setEmailPending(true);
        setMessage("登録メールへコードを送信しました。再送は60秒後から可能です。");
      }
    } catch (error) {
      if (generation.current === started) setMessage(error instanceof Error ? error.message : "登録を開始できませんでした。");
    } finally {
      if (generation.current === started) setBusy(false);
    }
  }
  async function change(method, enable) {
    if (!enable && !window.confirm(`${method === "totp" ? "Authenticator" : "メール"} の追加認証を解除しますか？`)) return;
    const started = generation.current;
    setBusy(true);
    setMessage("");
    try {
      await mfaApi.change(token, method, enable, code);
      if (generation.current !== started) return;
      clear();
      const completed = generation.current;
      await reload();
      if (generation.current === completed) setMessage("MFA 設定を更新しました。既存のログイン更新権限を失効したため、次回はログインし直してください。");
    } catch (error) {
      if (generation.current === started) setMessage(error instanceof Error ? error.message : "設定を変更できませんでした。");
    } finally {
      if (generation.current === started) {
        setBusy(false);
        setCode("");
      }
    }
  }
  return jsxs("section", { style: { background: "var(--bg-surface)", border: "1px solid var(--border)", borderRadius: "var(--radius)", padding: "1.5rem", marginTop: "1rem" }, children: [
    jsx("h2", { style: { fontSize: "1rem", marginBottom: "0.5rem" }, children: "二段階認証（MFA）" }),
    jsx("p", { children: "パスワードでログインするときに、Authenticator アプリまたはメールのコードで追加確認します。" }),
    jsx("p", { children: "Authenticator を使えなくなった場合に備え、パスキーやメールの確認方法も登録しておいてください。" }),
    message && jsx("p", { role: "status", style: { margin: "0.75rem 0", overflowWrap: "anywhere" }, children: message }),
    !status ? jsx("button", { type: "button", onClick: () => {
      void reload();
    }, children: "設定を再取得" }) : jsxs(Fragment, { children: [
      jsxs("p", { children: [
        "Authenticator: ",
        status.totpEnabled ? "有効" : "未登録",
        " ／ メール: ",
        status.emailEnabled ? "有効" : "無効"
      ] }),
      !token ? jsx(MfaAuthorization, { userId, status, onAuthorized: (value) => {
        clear();
        setToken(value);
        setMessage("");
      } }) : jsxs(Fragment, { children: [
        jsx("p", { children: "本人確認済みです。5分以内に設定を1件変更できます。" }),
        jsxs("div", { style: { display: "flex", flexWrap: "wrap", gap: "0.5rem", margin: "0.75rem 0" }, children: [
          status.totpEnabled ? jsx("button", { type: "button", disabled: busy, onClick: () => {
            void change("totp", false);
          }, children: "Authenticator を解除" }) : jsx("button", { type: "button", disabled: busy || !status.totpAvailable, onClick: () => {
            void prepare("totp");
          }, children: "Authenticator を登録" }),
          status.emailEnabled ? jsx("button", { type: "button", disabled: busy, onClick: () => {
            void change("email", false);
          }, children: "メール MFA を解除" }) : jsx("button", { type: "button", disabled: busy || !status.hasEmail || !status.emailMfaAvailable, onClick: () => {
            void prepare("email");
          }, children: "メール MFA を登録" })
        ] }),
        !status.totpAvailable && jsx("p", { children: "Authenticator の登録には、サーバー側の暗号化設定が必要です。" }),
        (!status.hasEmail || !status.emailMfaAvailable) && jsx("p", { children: "メール MFA にはメールアドレスとサーバーの送信設定が必要です。" }),
        setup && jsxs("div", { children: [
          jsx("p", { children: "Google Authenticator / Microsoft Authenticator などで QR を読み取ってください。" }),
          qr && jsx("img", { src: qr, width: 240, height: 240, alt: "Authenticator 登録用 QR コード" }),
          jsxs("details", { children: [
            jsx("summary", { children: "手動入力用キー" }),
            jsx("code", { style: { overflowWrap: "anywhere" }, children: setup.secret })
          ] }),
          jsx("p", { children: "このキーや QR を他人と共有しないでください。" })
        ] }),
        (setup || emailPending) && jsxs("form", { onSubmit: (event) => {
          event.preventDefault();
          void change(setup ? "totp" : "email", true);
        }, children: [
          jsxs("label", { children: [
            "6桁の確認コード ",
            jsx("input", { value: code, onChange: (event) => setCode(event.target.value), autoComplete: "one-time-code", inputMode: "numeric", pattern: "[0-9]{6}", maxLength: 6, required: true, disabled: busy })
          ] }),
          jsx("button", { type: "submit", disabled: busy, children: "コードを確認して有効にする" }),
          emailPending && jsx("button", { type: "button", disabled: busy, onClick: () => {
            void prepare("email");
          }, children: "メールを再送" })
        ] }),
        jsx("button", { type: "button", disabled: busy, onClick: clear, children: "設定を閉じる" })
      ] })
    ] })
  ] });
}
export {
  MfaSettingsSection
};
