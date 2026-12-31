import jsQR from "/vendor/jsqr.js";
import QRCode from "/vendor/qrcode.js";
const WIDTH = 720;
const QR_SIZE = 440;
function wrap(ctx, text, maxWidth) {
  const lines = [];
  let line = "";
  for (const ch of text) {
    if (ctx.measureText(line + ch).width > maxWidth && line) {
      lines.push(line);
      line = ch;
    } else {
      line += ch;
    }
  }
  if (line) lines.push(line);
  return lines;
}
async function renderRecoveryQrPng(code, issuedAt) {
  const qr = await QRCode.toDataURL(code, { width: QR_SIZE, margin: 2, errorCorrectionLevel: "M" });
  const image = new Image();
  await new Promise((resolve, reject) => {
    image.onload = () => resolve();
    image.onerror = () => reject(new Error("QR の画像を作れませんでした"));
    image.src = qr;
  });
  const canvas = document.createElement("canvas");
  canvas.width = WIDTH;
  canvas.height = 1040;
  const ctx = canvas.getContext("2d");
  if (!ctx) throw new Error("画像を作れませんでした");
  ctx.fillStyle = "#ffffff";
  ctx.fillRect(0, 0, canvas.width, canvas.height);
  ctx.fillStyle = "#111111";
  ctx.font = "bold 32px sans-serif";
  ctx.fillText("Cernere リカバリー QR", 40, 64);
  ctx.font = "20px sans-serif";
  ctx.fillText(`発行日: ${issuedAt.slice(0, 10)}`, 40, 100);
  ctx.drawImage(image, (WIDTH - QR_SIZE) / 2, 120, QR_SIZE, QR_SIZE);
  let y = 600;
  ctx.font = "bold 20px sans-serif";
  for (const line of wrap(ctx, "この画像を持つ人はアカウントを取り戻せます。他人に見せたり送ったりしないでください。", WIDTH - 80)) {
    ctx.fillText(line, 40, y);
    y += 30;
  }
  ctx.font = "18px sans-serif";
  for (const line of wrap(ctx, "端末と同じクラウド写真庫だけに置かず、印刷して保管するのがおすすめです。使うときは Cernere の「リカバリー QR で戻す」から読み込みます。", WIDTH - 80)) {
    ctx.fillText(line, 40, y);
    y += 28;
  }
  y += 16;
  ctx.font = "16px monospace";
  ctx.fillText("カメラが使えないときの手入力用:", 40, y);
  y += 26;
  for (const line of wrap(ctx, code, WIDTH - 80)) {
    ctx.fillText(line, 40, y);
    y += 24;
  }
  return canvas.toDataURL("image/png");
}
function downloadDataUrl(dataUrl, filename) {
  const a = document.createElement("a");
  a.href = dataUrl;
  a.download = filename;
  a.rel = "noopener";
  document.body.appendChild(a);
  a.click();
  a.remove();
}
async function decodeQrFromFile(file) {
  const bitmap = await createImageBitmap(file);
  const canvas = document.createElement("canvas");
  canvas.width = bitmap.width;
  canvas.height = bitmap.height;
  const ctx = canvas.getContext("2d");
  if (!ctx) return null;
  ctx.drawImage(bitmap, 0, 0);
  const data = ctx.getImageData(0, 0, canvas.width, canvas.height);
  return jsQR(data.data, data.width, data.height)?.data ?? null;
}
function createQrDetector() {
  const Ctor = globalThis.BarcodeDetector;
  return Ctor ? new Ctor({ formats: ["qr_code"] }) : null;
}
export {
  createQrDetector,
  decodeQrFromFile,
  downloadDataUrl,
  renderRecoveryQrPng
};
