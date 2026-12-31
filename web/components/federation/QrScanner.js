import { jsx, jsxs } from "/vendor/jsx.js";
import { useEffect, useRef, useState } from "/vendor/react.js";
import jsQR from "/vendor/jsqr.js";
import { decodeQrFromFile } from "../../lib/recovery-qr-image.js";
import { bodyTextStyle, messageStyle, secondaryButton } from "../security/panel-styles.js";
const SCAN_INTERVAL_MS = 250;
function QrScanner({ onRead, onCancel }) {
  const videoRef = useRef(null);
  const [cameraState, setCameraState] = useState("starting");
  const [error, setError] = useState("");
  const onReadRef = useRef(onRead);
  onReadRef.current = onRead;
  useEffect(() => {
    let stream = null;
    let timer = null;
    let stopped = false;
    const canvas = document.createElement("canvas");
    const stop = () => {
      stopped = true;
      if (timer !== null) window.clearInterval(timer);
      stream?.getTracks().forEach((track) => track.stop());
    };
    const scan = () => {
      const video = videoRef.current;
      if (!video || video.readyState < 2 || stopped) return;
      canvas.width = video.videoWidth;
      canvas.height = video.videoHeight;
      const ctx = canvas.getContext("2d", { willReadFrequently: true });
      if (!ctx || canvas.width === 0) return;
      ctx.drawImage(video, 0, 0, canvas.width, canvas.height);
      const frame = ctx.getImageData(0, 0, canvas.width, canvas.height);
      const found = jsQR(frame.data, frame.width, frame.height, { inversionAttempts: "dontInvert" });
      if (found?.data && onReadRef.current(found.data) === true) stop();
    };
    (async () => {
      if (!navigator.mediaDevices?.getUserMedia) {
        setCameraState("unavailable");
        return;
      }
      try {
        stream = await navigator.mediaDevices.getUserMedia({ video: { facingMode: "environment" }, audio: false });
        if (stopped) {
          stop();
          return;
        }
        const video = videoRef.current;
        if (!video) {
          stop();
          return;
        }
        video.srcObject = stream;
        await video.play();
        setCameraState("on");
        timer = window.setInterval(scan, SCAN_INTERVAL_MS);
      } catch {
        setCameraState("unavailable");
      }
    })();
    return stop;
  }, []);
  const readFile = async (file) => {
    if (!file) return;
    setError("");
    const text = await decodeQrFromFile(file).catch(() => null);
    if (!text) {
      setError("画像から QR を読めませんでした。QR 全体がはっきり写った画像を選んでください。");
      return;
    }
    onReadRef.current(text);
  };
  return jsxs("div", { children: [
    cameraState !== "unavailable" && jsx(
      "video",
      {
        ref: videoRef,
        playsInline: true,
        muted: true,
        style: { width: "100%", maxWidth: 360, borderRadius: "var(--radius)", background: "#000", display: "block" }
      }
    ),
    cameraState === "starting" && jsx("p", { style: bodyTextStyle, children: "カメラを起動しています…" }),
    cameraState === "on" && jsx("p", { style: bodyTextStyle, children: "QR をカメラに向けてください。" }),
    cameraState === "unavailable" && jsx("p", { style: bodyTextStyle, children: "カメラを使えません。QR を撮った写真やスクリーンショットを選んでください。" }),
    error && jsx("div", { role: "alert", style: messageStyle(true), children: error }),
    jsxs("label", { style: { ...bodyTextStyle, display: "block" }, children: [
      "画像から読む:",
      " ",
      jsx("input", { type: "file", accept: "image/*", onChange: (e) => {
        void readFile(e.target.files?.[0]);
      } })
    ] }),
    onCancel && jsx("button", { type: "button", onClick: onCancel, style: secondaryButton(false), children: "やめる" })
  ] });
}
export {
  QrScanner
};
