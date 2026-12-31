import { Fragment, jsx, jsxs } from "/vendor/jsx.js";
import { useCallback, useEffect, useState } from "/vendor/react.js";
import { RecoveryCodePanel } from "../../components/security/RecoveryCodePanel.js";
import { bodyTextStyle, messageStyle, panelStyle, panelTitleStyle, primaryButton } from "../../components/security/panel-styles.js";
import { useAuth } from "../../contexts/AuthContext.js";
import { recoveryCode } from "../../lib/passkey-account-api.js";
import { wsClient } from "../../lib/ws-client.js";
const EVENT_LABEL = {
  "session.new": "新しいログイン",
  "passkey.pairing_requested": "別の端末からパスキー追加の要求",
  "passkey.added": "パスキーの追加",
  "passkey.removed": "パスキーの削除",
  "recovery.requested": "リカバリー QR の使用 (回復待機の開始)",
  "recovery.cancelled": "回復の取り消し",
  "recovery.completed": "リカバリー QR による回復の完了",
  "recovery.code_reissued": "リカバリー QR の作り直し",
  "recovery.operator": "運用者による回復",
  "session.revoke_all": "すべての端末からログアウト",
  "alert_target.added": "通知の宛先の追加",
  "alert_target.removed": "通知の宛先の削除",
  "federation.joined": "新しい端末の連携",
  "federation.left": "連携から端末を外した",
  "federation.primary_changed": "連携の主の切り替え"
};
function RecoveryPanels() {
  const [recovery, setRecovery] = useState(null);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");
  const [info, setInfo] = useState("");
  const loadRecovery = useCallback(async () => setRecovery(await recoveryCode.status()), []);
  useEffect(() => {
    void loadRecovery().catch((e) => setError(e.message));
  }, [loadRecovery]);
  const cancelRecovery = async () => {
    if (!recovery?.pendingRecovery) return;
    setBusy(true);
    setError("");
    try {
      await recoveryCode.cancel(recovery.pendingRecovery.requestId);
      setInfo("回復を取り消しました。使われたリカバリー QR は無効にしました。下で新しい QR を作ってください。");
      await loadRecovery();
    } catch (e) {
      setError(e.message);
    } finally {
      setBusy(false);
    }
  };
  return jsxs(Fragment, { children: [
    error && jsx("div", { role: "alert", style: messageStyle(true), children: error }),
    info && jsx("div", { style: messageStyle(false), children: info }),
    recovery?.pendingRecovery && jsxs("div", { style: { ...panelStyle, borderColor: "var(--red)" }, children: [
      jsx("h2", { style: { ...panelTitleStyle, color: "var(--red)" }, children: "⚠ リカバリー QR による回復が進行中です" }),
      jsxs("p", { style: bodyTextStyle, children: [
        new Date(recovery.pendingRecovery.createdAt).toLocaleString(),
        " に",
        recovery.pendingRecovery.device ? ` ${recovery.pendingRecovery.device} から` : "",
        "始まりました。",
        jsx("strong", { children: new Date(recovery.pendingRecovery.eligibleAt).toLocaleString() }),
        " を過ぎると、この端末を含むすべてのパスキーが使えなくなります。 心当たりがなければ、すぐに取り消してください。"
      ] }),
      jsx("button", { type: "button", onClick: () => {
        void cancelRecovery();
      }, disabled: busy, style: primaryButton(busy), children: "回復を取り消す" })
    ] }),
    recovery && jsx(RecoveryCodePanel, { withoutProof: recovery.canIssueWithoutProof, hasActiveCode: recovery.hasActiveCode, onSaved: () => {
      void loadRecovery();
    } })
  ] });
}
function SecurityEventsPanel() {
  const { wsConnected } = useAuth();
  const [events, setEvents] = useState([]);
  const [error, setError] = useState("");
  const loadEvents = useCallback(async () => {
    const data = await wsClient.sendCommand("security_event", "list", {});
    setEvents(data.events);
  }, []);
  useEffect(() => {
    if (wsConnected) void loadEvents().catch((e) => setError(e.message));
  }, [wsConnected, loadEvents]);
  return jsxs("div", { style: panelStyle, children: [
    jsx("h2", { style: panelTitleStyle, children: "最近の出来事" }),
    jsx("p", { style: bodyTextStyle, children: "心当たりのないものがあれば、この画面の「ログイン中の端末」から該当する端末を失効させ、 パスキーの一覧から覚えのないパスキーを削除してください (全端末ログアウトだけではパスキーは消えません)。" }),
    error && jsx("div", { role: "alert", style: messageStyle(true), children: error }),
    events.length === 0 && !error && jsx("p", { style: bodyTextStyle, children: "まだありません。" }),
    jsx("ul", { style: { listStyle: "none", padding: 0, margin: 0 }, children: events.map((event) => jsxs("li", { style: { borderTop: "1px solid var(--border)", padding: "0.5rem 0", fontSize: "0.85rem" }, children: [
      jsx("span", { style: { color: event.severity === "critical" ? "var(--red)" : "var(--text)" }, children: EVENT_LABEL[event.kind] ?? event.kind }),
      jsxs("span", { style: { color: "var(--text-muted)" }, children: [
        " ",
        "— ",
        new Date(event.createdAt).toLocaleString(),
        event.detail.device ? ` / ${event.detail.device}` : ""
      ] })
    ] }, event.id)) })
  ] });
}
export {
  RecoveryPanels,
  SecurityEventsPanel
};
