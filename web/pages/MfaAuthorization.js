import { Fragment, jsx, jsxs } from "/vendor/jsx.js";
import { useState } from "/vendor/react.js";
import { mfaApi } from "../lib/mfa-api.js";
function MfaAuthorization({ userId, status, onAuthorized }) {
  const [password, setPassword] = useState("");
  const [challenge, setChallenge] = useState(null);
  const [method, setMethod] = useState("totp");
  const [code, setCode] = useState("");
  const [busy, setBusy] = useState(false);
  const [message, setMessage] = useState("");
  async function begin(passkey) {
    setBusy(true);
    setMessage("");
    try {
      const result = passkey ? await mfaApi.beginWithPasskey(userId) : await mfaApi.begin(password);
      setPassword("");
      if ("managementToken" in result) onAuthorized(result.managementToken);
      else {
        setChallenge(result);
        setMethod(result.mfaMethods[0] ?? "totp");
      }
    } catch (error) {
      setMessage(error instanceof Error ? error.message : "本人確認に失敗しました。");
    } finally {
      setBusy(false);
    }
  }
  async function verify() {
    if (!challenge) return;
    setBusy(true);
    setMessage("");
    try {
      onAuthorized((await mfaApi.verify(challenge.mfaToken, method, code)).managementToken);
    } catch (error) {
      setMessage(error instanceof Error ? error.message : "コードを確認できませんでした。");
    } finally {
      setBusy(false);
      setCode("");
    }
  }
  async function send() {
    if (!challenge) return;
    setBusy(true);
    setMessage("");
    try {
      await mfaApi.send(challenge.mfaToken);
      setMessage("登録メールへ送りました。再送は60秒後から可能です。");
    } catch (error) {
      setMessage(error instanceof Error ? error.message : "送信できませんでした。");
    } finally {
      setBusy(false);
    }
  }
  return jsxs("div", { children: [
    jsx("p", { children: "設定を変更するには、本人確認を行ってください。" }),
    message && jsx("p", { role: "status", children: message }),
    challenge ? jsxs("form", { onSubmit: (event) => {
      event.preventDefault();
      void verify();
    }, children: [
      jsxs("label", { children: [
        "現在の確認方法 ",
        jsx("select", { value: method, disabled: busy, onChange: (event) => {
          setMethod(event.target.value);
          setCode("");
          setMessage("");
        }, children: challenge.mfaMethods.map((item) => jsx("option", { value: item, children: item === "totp" ? "Authenticator アプリ" : "メール" }, item)) })
      ] }),
      method === "email" && jsx("button", { type: "button", disabled: busy, onClick: () => {
        void send();
      }, children: "コードを送信" }),
      jsxs("label", { children: [
        "6桁のコード ",
        jsx("input", { value: code, onChange: (event) => setCode(event.target.value), inputMode: "numeric", autoComplete: "one-time-code", pattern: "[0-9]{6}", maxLength: 6, required: true, disabled: busy })
      ] }),
      jsx("button", { type: "submit", disabled: busy, children: "本人確認を完了" }),
      jsx("button", { type: "button", disabled: busy, onClick: () => {
        setChallenge(null);
        setCode("");
      }, children: "最初からやり直す" }),
      jsx("p", { children: "開始から5分以内に入力してください。Authenticator の同じコードは再利用できません。" })
    ] }) : jsxs(Fragment, { children: [
      status.hasPassword && jsxs("form", { onSubmit: (event) => {
        event.preventDefault();
        void begin(false);
      }, children: [
        jsxs("label", { children: [
          "現在のパスワード ",
          jsx("input", { type: "password", autoComplete: "current-password", value: password, onChange: (event) => setPassword(event.target.value), required: true, maxLength: 1024, disabled: busy })
        ] }),
        jsx("button", { type: "submit", disabled: busy, children: "パスワードで本人確認" })
      ] }),
      status.hasPasskey && jsx("button", { type: "button", disabled: busy, onClick: () => {
        void begin(true);
      }, children: "パスキーで本人確認" }),
      !status.hasPassword && !status.hasPasskey && jsx("p", { children: "先に、このプロフィール画面でパスキーを登録してください。" })
    ] })
  ] });
}
export {
  MfaAuthorization
};
