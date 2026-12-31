// アカウントの復旧。リカバリー QR (24 時間待つ) と、管理者が出した回復リンク。
// Domain: web-frontend
import { during, find, localTime } from "./page.js";
import { call, forgetSession, keepSession, localAddress, loginAddress, rememberPasskey } from "./session.js";
import { startAuthentication, startRegistration, wasCancelled } from "./webauthn.js";

const back = localAddress(new URLSearchParams(location.search).get("return"));
const post = (action, body = {}) => call(`/api/auth/passkey/${action}`, body, { guest: true });
/** 押したら動く。閉じただけのときは、もう一度押せばよいことを伝える。 */
const run = (button, work) => during([button], () => work().catch((error) => { throw wasCancelled(error) ? new Error("パスキーの確認が終わりませんでした。もう一度お試しください。") : error; }));

const login = find("[data-back]");
if (login) login.href = loginAddress(back);

function chooseWay() {
  find("[data-to-qr]").href = `/recover/qr?${new URLSearchParams({ return: back })}`;
  const token = new URLSearchParams(location.hash.slice(1)).get("token");
  if (!token) return;
  history.replaceState(null, "", location.pathname + location.search); // リンクの値を、履歴に残さない
  find("[data-choices]").hidden = true;
  const panel = find("[data-operator]"), button = find("[data-use-link]");
  panel.hidden = false;
  button.addEventListener("click", () => run(button, async () => {
    const { options, ceremonyId } = await post("recovery-begin", { token });
    await post("recovery-finish", { token, ceremonyId, response: await startRegistration({ optionsJSON: options }) });
    rememberPasskey();
    forgetSession();
    panel.hidden = true;
    find("[data-done]").hidden = false;
  }));
}

function useQr() {
  const form = find("[data-recover-code]"), video = find("video"), scan = find("[data-scan]");
  form.addEventListener("submit", (event) => {
    event.preventDefault();
    void run(find("button", form), async () => {
      const { options, ceremonyId } = await post("recovery-code-begin", { code: form.elements.code.value.trim() });
      const { eligibleAt } = await post("recovery-code-finish", { ceremonyId, response: await startRegistration({ optionsJSON: options }) });
      form.reset();
      find("[data-eligible]").textContent = localTime(eligibleAt);
      find("[data-read]").hidden = true;
      find("[data-waiting]").hidden = false;
    });
  });
  find("#picture").addEventListener("change", ({ target }) => during([find("button", form)], async () => {
    const [file] = target.files;
    if (!file) return;
    const { readRecoveryQr } = await import("./recovery-qr.js");
    const code = await readRecoveryQr(file).catch(() => null);
    if (!code) throw new Error("この画像からは QR を読み取れませんでした。");
    form.elements.code.value = code;
  }));
  const confirm = find("[data-confirm-recovery]");
  confirm.addEventListener("click", () => run(confirm, async () => {
    const { options, confirmId } = await post("recovery-confirm-begin");
    const session = await post("recovery-confirm-finish", { confirmId, response: await startAuthentication({ optionsJSON: options }) });
    if (session.recovered === true) rememberPasskey();
    keepSession(session);
    // 前の QR は使えなくなったので、はじめの設定で新しい QR を作ってもらう。
    location.assign(`/onboarding?${new URLSearchParams({ return: back })}`);
  }));

  // カメラで読めるブラウザでだけ、ボタンを出す。
  if (!("BarcodeDetector" in window) || !navigator.mediaDevices?.getUserMedia) return;
  let camera = null;
  const stop = () => {
    for (const track of camera?.getTracks() ?? []) track.stop();
    camera = null;
    video.hidden = true;
    scan.textContent = "カメラで読み取る";
  };
  scan.hidden = false;
  scan.addEventListener("click", () => during([], async () => {
    if (camera) return stop();
    const detector = new BarcodeDetector({ formats: ["qr_code"] });
    camera = await navigator.mediaDevices.getUserMedia({ video: { facingMode: "environment" } }).catch(() => { throw new Error("カメラを使えませんでした。画像ファイルか手入力で読み込んでください。"); });
    video.srcObject = camera;
    video.hidden = false;
    scan.textContent = "カメラを止める";
    await video.play();
    const look = async () => {
      if (!camera) return;
      const [found] = await detector.detect(video).catch(() => []);
      if (!found?.rawValue) return void requestAnimationFrame(look);
      form.elements.code.value = found.rawValue;
      stop();
    };
    void look();
  }));
  window.addEventListener("pagehide", stop);
}

if (location.pathname === "/recover/qr") useQr();
else chooseWay();
