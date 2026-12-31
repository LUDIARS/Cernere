import { jsx, jsxs } from "/vendor/jsx.js";
import { useCallback, useEffect, useRef, useState } from "/vendor/react.js";
import QRCode from "/vendor/qrcode.js";
import { pairing } from "../../lib/passkey-account-api.js";
import {
  bodyTextStyle,
  inputStyle,
  messageStyle,
  panelStyle,
  panelTitleStyle,
  primaryButton,
  secondaryButton
} from "./panel-styles.js";
const POLL_MS = 3e3;
function PairingPanel({ title = "📱 別の端末を追加する", onAdded }) {
  const [pairingId, setPairingId] = useState(null);
  const [qr, setQr] = useState("");
  const [status, setStatus] = useState(null);
  const [code, setCode] = useState("");
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");
  const [info, setInfo] = useState("");
  const timer = useRef(null);
  const stopPolling = () => {
    if (timer.current !== null) window.clearInterval(timer.current);
    timer.current = null;
  };
  useEffect(() => stopPolling, []);
  const start = async () => {
    setBusy(true);
    setError("");
    setInfo("");
    setStatus(null);
    setCode("");
    try {
      const created = await pairing.create();
      setPairingId(created.pairingId);
      setQr(await QRCode.toDataURL(created.url, { width: 240, margin: 1 }));
    } catch (e) {
      setError(e.message);
    } finally {
      setBusy(false);
    }
  };
  const poll = useCallback(async (id) => {
    try {
      const next = await pairing.status(id);
      setStatus(next);
      if (next.state !== "waiting") stopPolling();
      if (next.state === "candidate") setQr("");
    } catch (e) {
      setError(e.message);
      stopPolling();
    }
  }, []);
  useEffect(() => {
    if (!pairingId) return;
    stopPolling();
    timer.current = window.setInterval(() => {
      void poll(pairingId);
    }, POLL_MS);
    return stopPolling;
  }, [pairingId, poll]);
  const approve = async () => {
    if (!status) return;
    setBusy(true);
    setError("");
    try {
      await pairing.approve(status, code.trim());
      setStatus({ ...status, state: "approved" });
      setInfo("追加しました。追加した端末で「ログイン」を押すと使えるようになります。");
      onAdded?.();
    } catch (e) {
      const err = e;
      setError(err.message);
      if (err.code === "pairing_match_locked") setStatus({ ...status, state: "rejected" });
    } finally {
      setBusy(false);
    }
  };
  const reject = async () => {
    if (!status) return;
    setBusy(true);
    try {
      await pairing.reject(status.pairingId);
      setStatus({ ...status, state: "rejected" });
      setInfo("拒否しました。心当たりがなければ「端末とログイン」の最近の出来事を確認してください。");
    } catch (e) {
      setError(e.message);
    } finally {
      setBusy(false);
    }
  };
  const state = status?.state ?? (pairingId ? "waiting" : null);
  return jsxs("div", { style: panelStyle, children: [
    jsx("h2", { style: panelTitleStyle, children: title }),
    jsxs("p", { style: bodyTextStyle, children: [
      "スマホなど別の端末でもログインできるようにします。下のボタンで QR を出し、追加したい端末のカメラで読み取ってください。 この QR は ",
      jsx("strong", { children: "3 分" }),
      "で無効になります。",
      jsx("strong", { children: "他人に見せたり、写真を送ったりしないでください。" })
    ] }),
    error && jsx("div", { role: "alert", style: messageStyle(true), children: error }),
    info && jsx("div", { style: messageStyle(false), children: info }),
    (state === null || state === "expired" || state === "rejected" || state === "approved") && jsx("button", { type: "button", onClick: () => {
      void start();
    }, disabled: busy, style: primaryButton(busy), children: state === null ? "QR を表示する" : state === "approved" ? "さらに別の端末を追加する" : "QR を出し直す" }),
    state === "expired" && jsx("p", { style: bodyTextStyle, children: "QR の期限が切れました。出し直してください。" }),
    state === "waiting" && qr && jsxs("div", { style: { textAlign: "center" }, children: [
      jsx("img", { src: qr, alt: "別の端末で読み取る QR コード", width: 240, height: 240 }),
      jsx("p", { style: bodyTextStyle, children: "追加する端末で読み取るのを待っています…" })
    ] }),
    state === "candidate" && status && jsxs("div", { children: [
      jsxs("p", { style: { ...bodyTextStyle, color: "var(--text)" }, children: [
        jsx("strong", { children: status.candidateLabel ?? "別の端末" }),
        " がパスキーを作りました。 その端末の画面に出ている ",
        jsx("strong", { children: "4 桁の番号" }),
        " を入力して承認してください。 自分の端末でなければ「拒否」を押してください。"
      ] }),
      jsx(
        "input",
        {
          inputMode: "numeric",
          autoComplete: "one-time-code",
          pattern: "[0-9]{4}",
          maxLength: 4,
          value: code,
          onChange: (e) => setCode(e.target.value.replace(/\D/g, "")),
          placeholder: "0000",
          style: { ...inputStyle, maxWidth: "8rem", letterSpacing: "0.3em", textAlign: "center", fontFamily: "monospace" }
        }
      ),
      jsxs("div", { style: { display: "flex", gap: "0.5rem", marginTop: "0.75rem" }, children: [
        jsx("button", { type: "button", onClick: () => {
          void approve();
        }, disabled: busy || code.length !== 4, style: primaryButton(busy || code.length !== 4), children: "承認する" }),
        jsx("button", { type: "button", onClick: () => {
          void reject();
        }, disabled: busy, style: secondaryButton(busy), children: "拒否" })
      ] })
    ] })
  ] });
}
export {
  PairingPanel
};
