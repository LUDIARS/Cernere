// リカバリー QR の画像。作るのも読むのもこのブラウザの中だけで、秘密の文字列をよそへ送らない。
// 画像に入れるのは QR・発行日・手入力用の文字列・注意だけ。名前や ID は入れない。
// Domain: web-frontend
import { make } from "./page.js";
import { qrDataUrl } from "./qr.js";

const WIDTH = 720, HEIGHT = 1040, QR_SIZE = 440, EDGE = 40;

/** PNG の data URL。 */
export async function drawRecoveryQr(code, issuedAt) {
  const qr = make("img", { src: qrDataUrl(code, { width: QR_SIZE, margin: 2 }) });
  await qr.decode();
  const canvas = make("canvas", { width: WIDTH, height: HEIGHT }), pen = canvas.getContext("2d");
  pen.fillStyle = "#fff";
  pen.fillRect(0, 0, WIDTH, HEIGHT);
  pen.fillStyle = "#111";
  /** 枠に入る所で折り返して書き、次の行の位置を返す。 */
  const write = (text, y, font, step) => {
    pen.font = font;
    let line = "";
    for (const letter of text) {
      if (line && pen.measureText(line + letter).width > WIDTH - EDGE * 2) {
        pen.fillText(line, EDGE, y);
        y += step;
        line = "";
      }
      line += letter;
    }
    pen.fillText(line, EDGE, y);
    return y + step;
  };
  write("Cernere リカバリー QR", 64, "bold 32px sans-serif", 36);
  write(`発行日: ${issuedAt.slice(0, 10)}`, 100, "20px sans-serif", 24);
  pen.drawImage(qr, (WIDTH - QR_SIZE) / 2, 120, QR_SIZE, QR_SIZE);
  let y = write("この画像を持つ人はアカウントを取り戻せます。他人に見せたり送ったりしないでください。", 600, "bold 20px sans-serif", 30);
  y = write("端末と同じクラウド写真庫だけに置かず、印刷して保管するのがおすすめです。使うときは Cernere の「リカバリー QR で戻す」から読み込みます。", y, "18px sans-serif", 28);
  y = write("カメラが使えないときの手入力用:", y + 16, "16px monospace", 26);
  write(code, y, "16px monospace", 24);
  return canvas.toDataURL("image/png");
}

/** 画像ファイルから QR の文字を読む。読めなければ null。読み取りの部品は大きいので、使うときだけ取る。 */
export async function readRecoveryQr(file) {
  const [{ default: decode }, picture] = await Promise.all([import("./vendor/jsqr.js"), createImageBitmap(file)]);
  const canvas = make("canvas", { width: picture.width, height: picture.height }), pen = canvas.getContext("2d");
  pen.drawImage(picture, 0, 0);
  return decode(pen.getImageData(0, 0, canvas.width, canvas.height).data, canvas.width, canvas.height, { inversionAttempts: "attemptBoth" })?.data ?? null;
}
