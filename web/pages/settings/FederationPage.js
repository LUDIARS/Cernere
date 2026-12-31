import { jsx, jsxs } from "/vendor/jsx.js";
import { useCallback, useEffect, useRef, useState } from "/vendor/react.js";
import QRCode from "/vendor/qrcode.js";
import { ApproveRequestPanel } from "../../components/federation/ApproveRequestPanel.js";
import { QrScanner } from "../../components/federation/QrScanner.js";
import { PairingPanel } from "../../components/security/PairingPanel.js";
import {
  bodyTextStyle,
  messageStyle,
  pageStyle,
  panelStyle,
  panelTitleStyle,
  primaryButton,
  secondaryButton
} from "../../components/security/panel-styles.js";
import {
  federationApprover,
  federationErrorMessage,
  federationSettings,
  joinUrlKind,
  readJoinToken
} from "../../lib/federation-api.js";
const POLL_MS = 2500;
const JOINED_VIA = {
  founder: "最初のアカウント",
  qr_new_device: "端末の追加",
  qr_existing_account: "既存のアカウントを連携"
};
function memberLabel(member) {
  return member.displayName.trim() || `アカウント ${member.userId.slice(0, 8)}`;
}
function FederationPage() {
  const [view, setView] = useState(null);
  const [request, setRequest] = useState(null);
  const [inviteQr, setInviteQr] = useState("");
  const [scanning, setScanning] = useState(false);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");
  const [info, setInfo] = useState("");
  const timer = useRef(null);
  const load = useCallback(async () => {
    try {
      setView(await federationSettings.describe());
    } catch (e) {
      setError(federationErrorMessage(e));
    }
  }, []);
  useEffect(() => {
    void load();
  }, [load]);
  const stopPolling = () => {
    if (timer.current !== null) window.clearInterval(timer.current);
    timer.current = null;
  };
  useEffect(() => stopPolling, []);
  const watch = (requestId) => {
    stopPolling();
    timer.current = window.setInterval(() => {
      federationApprover.describe(requestId).then((next) => {
        setRequest(next);
        if (next.state !== "open") {
          stopPolling();
          setInviteQr("");
        }
      }).catch((e) => {
        setError(federationErrorMessage(e));
        stopPolling();
        setInviteQr("");
      });
    }, POLL_MS);
  };
  const run = async (task, done) => {
    setBusy(true);
    setError("");
    setInfo("");
    try {
      await task();
      if (done) setInfo(done);
    } catch (e) {
      setError(federationErrorMessage(e));
      if (e.code === "federation_revision_conflict") void load();
    } finally {
      setBusy(false);
    }
  };
  const showInvite = () => run(async () => {
    setScanning(false);
    const invite = await federationApprover.createInvite();
    setRequest({ requestId: invite.requestId, state: "open", kind: null, device: null, expiresIn: invite.expiresIn, joinerServices: [], approvalResource: invite.requestId });
    setInviteQr(await QRCode.toDataURL(invite.joinUrl, { width: 240, margin: 1 }));
    watch(invite.requestId);
  });
  const onScanned = (text) => {
    if (joinUrlKind(text) === "join") {
      setError("これは「加わる側」で読む QR です。新しい端末で読んでください。");
      return false;
    }
    const token = readJoinToken(text);
    if (!token) return false;
    setScanning(false);
    void run(async () => {
      setRequest(await federationApprover.claim(token));
    });
    return true;
  };
  const onRequestChange = (next) => {
    setRequest(next);
    if (next.state === "approved") {
      window.setTimeout(() => {
        void load();
      }, 5e3);
    }
  };
  const setPrimary = (member) => run(async () => {
    if (!view) return;
    setView(await federationSettings.setPrimary(view, member.userId));
  }, `${memberLabel(member)} を主にしました。サービスでの番号は変わりません。`);
  const remove = (member) => run(async () => {
    if (!view) return;
    const next = await federationSettings.remove(view, member.userId);
    setView(next);
  }, member.isSelf ? "この連携から抜けました。" : `${memberLabel(member)} を連携から外しました。`);
  const self = view?.members.find((m) => m.isSelf);
  const iAmPrimary = !view?.federationId || self?.isPrimary === true;
  return jsxs("main", { style: pageStyle, children: [
    jsx("h1", { style: { fontSize: "1.4rem", fontWeight: 700 }, children: "アカウントの連携" }),
    jsx("p", { style: bodyTextStyle, children: "端末ごとに作ったアカウントを 1 人の利用者として束ねます。どのアカウントで入っても、サービスには同じ利用者として伝わります。 名前などの表示は「主」のアカウントのものを使います。" }),
    error && jsx("div", { role: "alert", style: messageStyle(true), children: error }),
    info && jsx("div", { style: messageStyle(false), children: info }),
    jsxs("div", { style: panelStyle, children: [
      jsx("h2", { style: panelTitleStyle, children: "🔗 連携しているアカウント" }),
      !view ? jsx("p", { style: bodyTextStyle, children: "読み込んでいます…" }) : !view.federationId ? jsx("p", { style: bodyTextStyle, children: "まだほかのアカウントと連携していません。下の「端末を追加する」から追加できます。" }) : jsx("ul", { style: { listStyle: "none", padding: 0, margin: 0 }, children: view.members.map((member) => jsxs("li", { style: { padding: "0.6rem 0", borderTop: "1px solid var(--border)" }, children: [
        jsxs("div", { style: { display: "flex", gap: "0.5rem", alignItems: "center", flexWrap: "wrap" }, children: [
          jsx("strong", { children: memberLabel(member) }),
          member.isPrimary && jsx("span", { style: { fontSize: "0.75rem", color: "var(--accent)" }, children: "主" }),
          member.isSelf && jsx("span", { style: { fontSize: "0.75rem", color: "var(--text-muted)" }, children: "この端末" })
        ] }),
        jsxs("div", { style: { ...bodyTextStyle, marginBottom: "0.4rem" }, children: [
          JOINED_VIA[member.joinedVia] ?? member.joinedVia,
          " ・ ",
          new Date(member.joinedAt).toLocaleDateString(),
          " ・ パスキー ",
          member.passkeyCount,
          " 個"
        ] }),
        jsxs("div", { style: { display: "flex", gap: "0.5rem", flexWrap: "wrap" }, children: [
          iAmPrimary && !member.isPrimary && jsx("button", { type: "button", onClick: () => {
            void setPrimary(member);
          }, disabled: busy, style: secondaryButton(busy), children: "主にする" }),
          (member.isSelf || iAmPrimary && !member.isSelf) && jsx("button", { type: "button", onClick: () => {
            void remove(member);
          }, disabled: busy, style: secondaryButton(busy), children: member.isSelf ? "この連携から抜ける" : "連携から外す" })
        ] })
      ] }, member.userId)) }),
      view?.federationId && jsx("p", { style: { ...bodyTextStyle, marginTop: "0.75rem" }, children: "外したアカウントは、サービスでは別の利用者 (そのアカウント自身) に戻ります。連携で使っていたサービスのデータは連携に残ります。" })
    ] }),
    jsxs("div", { style: panelStyle, children: [
      jsx("h2", { style: panelTitleStyle, children: "📲 端末を追加する" }),
      jsx("p", { style: bodyTextStyle, children: "新しい端末でこのアカウントを使えるようにします。新しい端末には端末用のアカウントができ、この連携に加わります。 カメラがある側で QR を読んでください。新しい端末に出る 4 桁を入れ、この端末のパスキーで承認します。" }),
      !request || request.state === "locked" || request.state === "completed" ? jsxs("div", { style: { display: "flex", gap: "0.5rem", flexWrap: "wrap" }, children: [
        jsx("button", { type: "button", onClick: () => {
          void showInvite();
        }, disabled: busy, style: primaryButton(busy), children: "QR を出す" }),
        jsx("button", { type: "button", onClick: () => {
          stopPolling();
          setRequest(null);
          setScanning(true);
        }, disabled: busy, style: secondaryButton(busy), children: "新しい端末の QR を読む" })
      ] }) : null,
      inviteQr && request?.state === "open" && jsxs("div", { style: { textAlign: "center", marginTop: "0.75rem" }, children: [
        jsx("img", { src: inviteQr, alt: "新しい端末で読み取る QR コード", width: 240, height: 240 }),
        jsx("p", { style: bodyTextStyle, children: "新しい端末のカメラで読んでください。10 分で無効になります。他人に見せないでください。" })
      ] }),
      scanning && jsx(QrScanner, { onRead: onScanned, onCancel: () => setScanning(false) }),
      jsxs("p", { style: { ...bodyTextStyle, marginTop: "0.75rem" }, children: [
        "既にある別のアカウントをこの連携に加えるときは、そのアカウントでログインした端末で ",
        jsx("a", { href: "/federate/join", children: "/federate/join" }),
        " を開き、 この画面と QR でつないでください。そのアカウントで使っていたサービスのデータは連携へ移りません。"
      ] })
    ] }),
    request && request.state !== "open" && jsx(ApproveRequestPanel, { view: request, onChange: onRequestChange }),
    jsx("h2", { style: { fontSize: "1.1rem", fontWeight: 600, marginTop: "2rem" }, children: "同じアカウントにパスキーを足す (別の端末を追加)" }),
    jsx("p", { style: bodyTextStyle, children: "「端末を追加する」は端末ごとにアカウントを作って束ねます。こちらはこのアカウントそのものに別の端末のパスキーを足します。 どちらでも、その端末から同じ利用者としてサービスを使えます。" }),
    jsx(PairingPanel, {})
  ] });
}
export {
  FederationPage
};
