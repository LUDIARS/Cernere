import { jsx, jsxs } from "/vendor/jsx.js";
import { useCallback, useEffect, useRef, useState } from "/vendor/react.js";
import QRCode from "/vendor/qrcode.js";
import { QrScanner } from "../../components/federation/QrScanner.js";
import { ServiceUsageWarning } from "../../components/federation/ServiceUsageWarning.js";
import { DeviceEnrollmentPreference } from "../../components/federation/DeviceEnrollmentPreference.js";
import {
  bodyTextStyle,
  messageStyle,
  pageStyle,
  panelStyle,
  panelTitleStyle,
  primaryButton,
  secondaryButton
} from "../../components/security/panel-styles.js";
import { getAccessToken } from "../../lib/browser-token-store.js";
import { isMobileDevice } from "../../lib/device-kind.js";
import {
  federationDevice,
  federationErrorMessage,
  joinUrlKind,
  readJoinToken
} from "../../lib/federation-api.js";
import { readReturnPath } from "../onboarding/onboarding-return.js";
const POLL_MS = 2500;
function JoinRequestPage({ newDevice = false } = {}) {
  const returnTo = readReturnPath(window.location.search);
  const loggedIn = !newDevice && getAccessToken() !== null;
  const mobile = isMobileDevice();
  const pcEnrollment = newDevice && !mobile;
  const [ticket, setTicket] = useState(null);
  const [qr, setQr] = useState("");
  const [state, setState] = useState(null);
  const [scanning, setScanning] = useState(false);
  const [services, setServices] = useState(null);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");
  const [prepared, setPrepared] = useState(null);
  const timer = useRef(null);
  const stopPolling = () => {
    if (timer.current !== null) window.clearInterval(timer.current);
    timer.current = null;
  };
  useEffect(() => stopPolling, []);
  const claimInvite = useCallback(async (token) => {
    setBusy(true);
    setError("");
    try {
      const claimed = await federationDevice.claimInvite(token, newDevice);
      setTicket(claimed);
      setState("claimed");
      setQr("");
    } catch (e) {
      setError(federationErrorMessage(e));
    } finally {
      setBusy(false);
    }
  }, [newDevice]);
  useEffect(() => {
    const token = readJoinToken(window.location.href);
    if (!token || !window.location.hash) return;
    window.history.replaceState(null, "", window.location.pathname + window.location.search);
    void claimInvite(token);
  }, [claimInvite]);
  useEffect(() => {
    if (!loggedIn) return;
    federationDevice.myServices().then(setServices).catch(() => setServices([]));
  }, [loggedIn]);
  useEffect(() => {
    if (!ticket) return;
    stopPolling();
    timer.current = window.setInterval(() => {
      federationDevice.status(ticket).then((next) => {
        setState(next.state);
        if (next.state !== "open" && next.state !== "claimed") stopPolling();
        if (next.state !== "open") setQr("");
      }).catch((e) => {
        setError(federationErrorMessage(e));
        stopPolling();
      });
    }, POLL_MS);
    return stopPolling;
  }, [ticket]);
  const showQr = async () => {
    setBusy(true);
    setError("");
    try {
      const created = await federationDevice.createRequest(newDevice);
      setTicket(created);
      setState("open");
      setQr(await QRCode.toDataURL(created.approveUrl, { width: 260, margin: 1 }));
    } catch (e) {
      setError(federationErrorMessage(e));
    } finally {
      setBusy(false);
    }
  };
  const onScanned = (text) => {
    if (joinUrlKind(text) === "approve") {
      setError("これは「承認する側」で読む QR です。使っている端末で読んでください。");
      return false;
    }
    const token = readJoinToken(text);
    if (!token) return false;
    setScanning(false);
    void claimInvite(token);
    return true;
  };
  const complete = async () => {
    if (!ticket) return;
    setBusy(true);
    setError("");
    try {
      if (loggedIn) {
        await federationDevice.completeAsExistingAccount(ticket);
        window.location.assign("/settings/federation");
      } else {
        if (!prepared) {
          const save = await federationDevice.prepareNewDevice(ticket, newDevice);
          setPrepared(() => save);
          setBusy(false);
          return;
        }
        setPrepared(null);
        await prepared();
        window.location.assign(`/onboarding?${new URLSearchParams({ return: returnTo, federated: "1" }).toString()}`);
      }
    } catch (e) {
      setError(federationErrorMessage(e));
      setBusy(false);
    }
  };
  const restart = () => {
    setPrepared(null);
    stopPolling();
    setTicket(null);
    setState(null);
    setQr("");
    setError("");
  };
  return jsxs("main", { style: pageStyle, children: [
    jsx("h1", { style: { fontSize: "1.4rem", fontWeight: 700 }, children: loggedIn ? "このアカウントをほかのアカウントと連携する" : "端末を追加する" }),
    jsx("p", { style: bodyTextStyle, children: pcEnrollment ? "次回からこのPCでもログインできるように、PC用のパスキーを登録します。スマホでログインした後も、PCへの登録にはスマホでの承認が必要です。" : "すでにCernereを使っている端末で承認してから、この端末の登録を進めます。登録する端末にQRを表示し、承認する端末で読み取れます。" }),
    pcEnrollment && jsxs("ol", { style: bodyTextStyle, children: [
      jsx("li", { children: "このPCで「QRを表示する」を押します。" }),
      jsx("li", { children: "スマホのカメラで読み取り、PCに表示された4桁の番号をスマホで入力して承認します。" }),
      jsx("li", { children: "このPCに戻り、パスキーを登録します。名前やサービスの記録はそのまま使えます。" })
    ] }),
    error && jsx("div", { role: "alert", style: messageStyle(true), children: error }),
    loggedIn && services && jsx(ServiceUsageWarning, { services, subject: "このアカウント" }),
    !ticket && !scanning && jsxs("div", { style: panelStyle, children: [
      jsx("h2", { style: panelTitleStyle, children: pcEnrollment ? "スマホで登録を承認する" : "📷 QRで端末をつなぐ" }),
      jsxs("div", { style: { display: "flex", gap: "0.5rem", flexWrap: "wrap" }, children: [
        jsx("button", { type: "button", onClick: () => {
          void showQr();
        }, disabled: busy, style: primaryButton(busy), children: pcEnrollment ? "QRを表示する（スマホで読み取る）" : "この端末に QR を出す" }),
        jsx("button", { type: "button", onClick: () => setScanning(true), disabled: busy, style: mobile ? primaryButton(busy) : secondaryButton(busy), children: pcEnrollment ? "逆にPCのカメラで読み取る" : "カメラで QR を読む" })
      ] }),
      jsxs("p", { style: { ...bodyTextStyle, marginTop: "0.75rem" }, children: [
        pcEnrollment ? "PCのカメラを使う場合は、" : "「カメラで QR を読む」は、",
        "承認する端末の 設定 →「アカウントの連携」→「端末を追加する (QR を出す)」で出した QR を読みます。"
      ] })
    ] }),
    scanning && jsxs("div", { style: panelStyle, children: [
      jsx("h2", { style: panelTitleStyle, children: "📷 使っている端末の QR を読む" }),
      jsx(QrScanner, { onRead: onScanned, onCancel: () => setScanning(false) })
    ] }),
    ticket && (state === "open" || state === "claimed") && jsxs("div", { style: panelStyle, children: [
      qr && state === "open" && jsxs("div", { style: { textAlign: "center" }, children: [
        jsx("img", { src: qr, alt: "使っている端末で読み取る QR コード", width: 260, height: 260 }),
        jsxs("p", { style: bodyTextStyle, children: [
          pcEnrollment ? "Cernereにログインしているスマホのカメラで読み取ってください。" : "承認する端末のカメラで読み取ってください。",
          "この QR は 10 分で無効になります。他人に見せないでください。"
        ] })
      ] }),
      jsx("p", { style: { ...bodyTextStyle, color: "var(--text)" }, children: pcEnrollment ? "スマホの承認画面で、次の4桁を入力してください:" : "承認する端末で、次の番号を入力してください:" }),
      jsx("p", { style: { fontSize: "2rem", fontFamily: "monospace", letterSpacing: "0.4em", textAlign: "center" }, "aria-label": "確認の番号", children: ticket.code }),
      jsx("p", { style: bodyTextStyle, children: pcEnrollment ? "スマホでの承認を待っています。承認後はこのPCに戻ってください。" : "承認を待っています…" })
    ] }),
    ticket && state === "approved" && jsxs("div", { style: panelStyle, children: [
      jsx("h2", { style: panelTitleStyle, children: "✅ 承認されました" }),
      jsx("p", { style: bodyTextStyle, children: loggedIn ? "このアカウントのパスキーで本人確認すると連携します。" : "この端末にパスキーを作ると、いま使っているアカウントと同じ利用者としてサービスを使えます。名前は入力しなくてかまいません。" }),
      jsx("button", { type: "button", onClick: () => {
        void complete();
      }, disabled: busy, style: primaryButton(busy), children: busy ? "処理中…" : loggedIn ? "パスキーで確認して連携する" : prepared ? pcEnrollment ? "このPCにパスキーを保存する" : "この端末にパスキーを保存する" : "パスキーの登録へ進む" })
    ] }),
    (state === "locked" || state === "completed") && jsxs("div", { style: panelStyle, children: [
      jsx("p", { style: bodyTextStyle, children: state === "locked" ? "番号の入力に失敗したため、この端末の追加は無効になりました。" : "この端末の追加は完了しています。" }),
      jsx("button", { type: "button", onClick: restart, style: secondaryButton(false), children: "最初からやり直す" })
    ] }),
    newDevice && jsx(DeviceEnrollmentPreference, { returnTo, busy })
  ] });
}
export {
  JoinRequestPage
};
