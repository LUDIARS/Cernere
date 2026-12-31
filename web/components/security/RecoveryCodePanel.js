import { jsx, jsxs } from "/vendor/jsx.js";
import { useState } from "/vendor/react.js";
import { getStoredUser } from "../../lib/api.js";
import { recoveryCode } from "../../lib/passkey-account-api.js";
import { decodeQrFromFile, downloadDataUrl, renderRecoveryQrPng } from "../../lib/recovery-qr-image.js";
import {
  bodyTextStyle,
  messageStyle,
  panelStyle,
  panelTitleStyle,
  primaryButton,
  secondaryButton
} from "./panel-styles.js";
function RecoveryCodePanel({ withoutProof, hasActiveCode, onSaved }) {
  const [image, setImage] = useState("");
  const [code, setCode] = useState("");
  const [issuedAt, setIssuedAt] = useState("");
  const [downloaded, setDownloaded] = useState(false);
  const [verified, setVerified] = useState(null);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");
  const issue = async () => {
    const user = getStoredUser();
    if (!user) {
      setError("ログインが必要です");
      return;
    }
    setBusy(true);
    setError("");
    try {
      const issued = await recoveryCode.issue(user.id, withoutProof);
      setCode(issued.code);
      setIssuedAt(issued.issuedAt);
      setImage(await renderRecoveryQrPng(issued.code, issued.issuedAt));
      setDownloaded(false);
      setVerified(null);
    } catch (e) {
      setError(e.message);
    } finally {
      setBusy(false);
    }
  };
  const download = () => {
    downloadDataUrl(image, `cernere-recovery-${issuedAt.slice(0, 10)}.png`);
    setDownloaded(true);
    onSaved?.();
  };
  const verifyFile = async (file) => {
    if (!file) return;
    try {
      setVerified(await decodeQrFromFile(file) === code);
    } catch {
      setVerified(false);
    }
  };
  return jsxs("div", { style: panelStyle, children: [
    jsx("h2", { style: panelTitleStyle, children: "🔑 リカバリー QR" }),
    jsxs("p", { style: bodyTextStyle, children: [
      "すべての端末をなくしたときに、この QR でアカウントを取り戻せます (取り戻しには 24 時間かかり、その間は今の端末から取り消せます)。",
      jsx("strong", { children: "この画像を持つ人は誰でもアカウントを取り戻す手続きを始められます。" }),
      "印刷して保管するか、端末とは別の場所に保存してください。"
    ] }),
    hasActiveCode && !image && jsx("p", { style: bodyTextStyle, children: "すでに発行済みです。作り直すと、前の QR は使えなくなります。" }),
    error && jsx("div", { role: "alert", style: messageStyle(true), children: error }),
    !image && jsx("button", { type: "button", onClick: () => {
      void issue();
    }, disabled: busy, style: primaryButton(busy), children: hasActiveCode ? "リカバリー QR を作り直す" : "リカバリー QR を作る" }),
    image && jsxs("div", { children: [
      jsx("img", { src: image, alt: "リカバリー QR", style: { width: "100%", maxWidth: 360, display: "block", margin: "0 auto 0.75rem", border: "1px solid var(--border)" } }),
      jsx("button", { type: "button", onClick: download, style: primaryButton(false), children: downloaded ? "もう一度ダウンロード" : "画像をダウンロード" }),
      downloaded && jsxs("div", { style: { marginTop: "0.75rem" }, children: [
        jsxs("label", { style: bodyTextStyle, children: [
          "保存できたか確かめる (任意): 保存した画像を選んでください",
          jsx("input", { type: "file", accept: "image/*", onChange: (e) => {
            void verifyFile(e.target.files?.[0]);
          }, style: { display: "block", marginTop: "0.25rem" } })
        ] }),
        verified === true && jsx("div", { style: messageStyle(false), children: "✓ 保存した画像から QR を読み取れました。" }),
        verified === false && jsx("div", { role: "alert", style: messageStyle(true), children: "この画像からは今の QR を読み取れません。もう一度ダウンロードしてください。" })
      ] }),
      jsx("button", { type: "button", onClick: () => {
        setImage("");
        setCode("");
      }, style: { ...secondaryButton(false), marginTop: "0.75rem" }, children: "閉じる (この QR は二度と表示できません)" })
    ] })
  ] });
}
export {
  RecoveryCodePanel
};
