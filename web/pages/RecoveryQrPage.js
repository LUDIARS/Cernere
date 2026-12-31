import { jsx, jsxs } from "/vendor/jsx.js";
import { useEffect, useRef, useState } from "/vendor/react.js";
import { bodyTextStyle, inputStyle, messageStyle, pageStyle, panelStyle, panelTitleStyle, primaryButton, secondaryButton } from "../components/security/panel-styles.js";
import { recoveryWithCode } from "../lib/passkey-account-api.js";
import { createQrDetector, decodeQrFromFile } from "../lib/recovery-qr-image.js";
import { onboardingUrl, readReturnPath } from "./onboarding/onboarding-return.js";
function RecoveryQrPage() {
  const [code, setCode] = useState("");
  const [phase, setPhase] = useState("input");
  const [eligibleAt, setEligibleAt] = useState("");
  const [error, setError] = useState("");
  const [scanning, setScanning] = useState(false);
  const videoRef = useRef(null);
  const streamRef = useRef(null);
  const canScan = Boolean(createQrDetector()) && Boolean(navigator.mediaDevices?.getUserMedia);
  const stopCamera = () => {
    streamRef.current?.getTracks().forEach((t) => t.stop());
    streamRef.current = null;
    setScanning(false);
  };
  useEffect(() => stopCamera, []);
  const scan = async () => {
    const detector = createQrDetector();
    if (!detector) return;
    setError("");
    try {
      const stream = await navigator.mediaDevices.getUserMedia({ video: { facingMode: "environment" } });
      streamRef.current = stream;
      setScanning(true);
      const video = videoRef.current;
      if (!video) return;
      video.srcObject = stream;
      await video.play();
      const tick = async () => {
        if (!streamRef.current) return;
        const found = await detector.detect(video).catch(() => []);
        if (found[0]?.rawValue) {
          setCode(found[0].rawValue);
          stopCamera();
          return;
        }
        requestAnimationFrame(() => {
          void tick();
        });
      };
      void tick();
    } catch {
      stopCamera();
      setError("カメラを使えませんでした。画像ファイルか手入力で読み込んでください。");
    }
  };
  const fromFile = async (file) => {
    if (!file) return;
    setError("");
    const decoded = await decodeQrFromFile(file).catch(() => null);
    if (decoded) setCode(decoded);
    else setError("この画像からは QR を読み取れませんでした。");
  };
  const start = async () => {
    setPhase("registering");
    setError("");
    try {
      const result = await recoveryWithCode.start(code);
      setEligibleAt(result.eligibleAt);
      setCode("");
      setPhase("pending");
    } catch (e) {
      setError(e.message);
      setPhase("input");
    }
  };
  const confirm = async () => {
    setPhase("confirming");
    setError("");
    try {
      await recoveryWithCode.confirm();
      window.location.assign(onboardingUrl(readReturnPath(window.location.search)));
    } catch (e) {
      setError(e.message);
      setPhase(eligibleAt ? "pending" : "input");
    }
  };
  return jsxs("main", { style: pageStyle, children: [
    jsx("h1", { style: { fontSize: "1.4rem", fontWeight: 700 }, children: "リカバリー QR で戻す" }),
    error && jsx("div", { role: "alert", style: messageStyle(true), children: error }),
    (phase === "input" || phase === "registering") && jsxs("div", { style: panelStyle, children: [
      jsx("h2", { style: panelTitleStyle, children: "1. QR を読み込む" }),
      jsxs("p", { style: bodyTextStyle, children: [
        "登録のときに保存したリカバリー QR を読み込み、この端末に新しいパスキーを作ります。 作ってから ",
        jsx("strong", { children: "24 時間後" }),
        " に回復が完了します (その間に、なくしたはずの端末から取り消されると回復しません)。"
      ] }),
      canScan && !scanning && jsx("button", { type: "button", onClick: () => {
        void scan();
      }, style: secondaryButton(false), children: "カメラで読み取る" }),
      jsx("video", { ref: videoRef, muted: true, playsInline: true, style: { width: "100%", display: scanning ? "block" : "none", marginTop: "0.5rem" } }),
      scanning && jsx("button", { type: "button", onClick: stopCamera, style: { ...secondaryButton(false), marginTop: "0.5rem" }, children: "カメラを止める" }),
      jsxs("label", { style: { ...bodyTextStyle, display: "block", marginTop: "0.75rem" }, children: [
        "画像ファイルから読み込む",
        jsx("input", { type: "file", accept: "image/*", onChange: (e) => {
          void fromFile(e.target.files?.[0]);
        }, style: { display: "block", marginTop: "0.25rem" } })
      ] }),
      jsxs("label", { style: { ...bodyTextStyle, display: "block" }, children: [
        "手入力 (画像の下に印字された文字列)",
        jsx("input", { value: code, onChange: (e) => setCode(e.target.value), autoComplete: "off", spellCheck: false, style: { ...inputStyle, fontFamily: "monospace", marginTop: "0.25rem" } })
      ] }),
      jsx(
        "button",
        {
          type: "button",
          onClick: () => {
            void start();
          },
          disabled: !code.trim() || phase === "registering",
          style: { ...primaryButton(!code.trim() || phase === "registering"), marginTop: "0.75rem" },
          children: phase === "registering" ? "パスキーを作っています…" : "新しいパスキーを作る"
        }
      )
    ] }),
    (phase === "pending" || phase === "confirming") && jsxs("div", { style: panelStyle, children: [
      jsx("h2", { style: panelTitleStyle, children: "2. 24 時間待つ" }),
      jsxs("p", { style: bodyTextStyle, children: [
        "回復の手続きを始めました。",
        jsx("strong", { children: new Date(eligibleAt).toLocaleString() }),
        " 以降に、 下のボタンで新しいパスキーを使って回復を完了してください。それまでは今までのパスキーも使えます。"
      ] }),
      jsx("p", { style: bodyTextStyle, children: "この画面を閉じても大丈夫です。期限後にこのページを開き直して「回復を完了する」を押してください。" })
    ] }),
    jsxs("div", { style: panelStyle, children: [
      jsx("h2", { style: panelTitleStyle, children: "回復を完了する" }),
      jsx("p", { style: bodyTextStyle, children: "24 時間が過ぎたら、この端末に作った新しいパスキーで完了します。完了すると、古いパスキーとすべての端末のログインは使えなくなります。" }),
      jsx("button", { type: "button", onClick: () => {
        void confirm();
      }, disabled: phase === "confirming", style: primaryButton(phase === "confirming"), children: phase === "confirming" ? "確認しています…" : "回復を完了する" })
    ] })
  ] });
}
export {
  RecoveryQrPage
};
