import { jsx, jsxs } from "/vendor/jsx.js";
import { useCallback, useEffect, useState } from "/vendor/react.js";
import { useAuth } from "../../contexts/AuthContext.js";
import { authorizeAction } from "../../lib/action-auth.js";
import { runChain } from "../../lib/chain-client.js";
import { wsClient } from "../../lib/ws-client.js";
import {
  bodyTextStyle,
  inputStyle,
  messageStyle,
  panelStyle,
  panelTitleStyle,
  primaryButton,
  secondaryButton
} from "./panel-styles.js";
const LABEL = { discord: "Discord (DM)", google: "Google (確認済みメール)" };
function startAlert(channel) {
  return runChain({
    path: "/api/login-alert/start",
    fields: { channel },
    previous: () => wsClient.sendCommand("login_alert", "start", { channel }),
    proof: () => authorizeAction("login_alert.manage", channel),
    messages: {
      "not-linked": "先に Discord を連携してください。",
      "already-active": "この宛先には、もう通知しています。",
      refused: "Discord がこの宛先への DM を受け付けませんでした。DM を受け取る設定か確かめてください。",
      "rate-limited": "Discord が混み合っています。時間を置いてやり直してください。",
      "target-changed": "送っている間に連携が変わりました。最初からやり直してください。"
    }
  });
}
function AlertTargetsPanel() {
  const { wsConnected } = useAuth();
  const [view, setView] = useState(null);
  const [codes, setCodes] = useState({ discord: "", google: "" });
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");
  const [info, setInfo] = useState("");
  const load = useCallback(async () => {
    setView(await wsClient.sendCommand("login_alert", "list", {}));
  }, []);
  useEffect(() => {
    if (wsConnected) void load().catch((e) => setError(e.message));
  }, [wsConnected, load]);
  const run = async (fn, done) => {
    setBusy(true);
    setError("");
    setInfo("");
    try {
      await fn();
      setInfo(done);
      await load();
    } catch (e) {
      setError(e.message);
    } finally {
      setBusy(false);
    }
  };
  return jsxs("div", { style: panelStyle, children: [
    jsx("h2", { style: panelTitleStyle, children: "🔔 ログイン通知" }),
    jsx("p", { style: bodyTextStyle, children: "新しいログイン、パスキーの追加、リカバリー QR の使用などを知らせます。宛先は連携済みの Discord か Google から選べます。 Cernere はログインリンクを送らず、DM やメールでパスキーや QR を尋ねることはありません。" }),
    error && jsx("div", { role: "alert", style: messageStyle(true), children: error }),
    info && jsx("div", { style: messageStyle(false), children: info }),
    !view && jsx("p", { style: bodyTextStyle, children: "読み込み中…" }),
    view && ["discord", "google"].map((channel) => {
      const target = view.targets.find((t) => t.channel === channel);
      return jsxs("div", { style: { borderTop: "1px solid var(--border)", paddingTop: "0.75rem", marginTop: "0.75rem" }, children: [
        jsx("strong", { children: LABEL[channel] }),
        !view.linked[channel] && jsx("p", { style: bodyTextStyle, children: "未連携です。プロフィールの「連携アカウント」から連携すると設定できます。" }),
        view.linked[channel] && !target && jsx("div", { style: { marginTop: "0.5rem" }, children: jsx(
          "button",
          {
            type: "button",
            disabled: busy,
            style: primaryButton(busy),
            onClick: () => {
              void run(() => startAlert(channel), "確認番号を送りました。届いた 6 桁を入力してください。");
            },
            children: "この宛先に通知する"
          }
        ) }),
        target && !target.verified && jsxs("div", { style: { marginTop: "0.5rem" }, children: [
          jsx("p", { style: bodyTextStyle, children: "届いた 6 桁の確認番号を入力してください (10 分で無効になります)。" }),
          jsx(
            "input",
            {
              inputMode: "numeric",
              maxLength: 6,
              value: codes[channel],
              placeholder: "000000",
              onChange: (e) => setCodes({ ...codes, [channel]: e.target.value.replace(/\D/g, "") }),
              style: { ...inputStyle, maxWidth: "10rem", fontFamily: "monospace", letterSpacing: "0.2em" }
            }
          ),
          jsxs("div", { style: { display: "flex", gap: "0.5rem", marginTop: "0.5rem" }, children: [
            jsx(
              "button",
              {
                type: "button",
                disabled: busy || codes[channel].length !== 6,
                style: primaryButton(busy || codes[channel].length !== 6),
                onClick: () => {
                  void run(() => wsClient.sendCommand("login_alert", "verify", { channel, code: codes[channel] }), "通知を有効にしました。");
                },
                children: "確認する"
              }
            ),
            jsx(
              "button",
              {
                type: "button",
                disabled: busy,
                style: secondaryButton(busy),
                onClick: () => {
                  void run(() => startAlert(channel), "確認番号を送り直しました。");
                },
                children: "送り直す"
              }
            )
          ] })
        ] }),
        target?.verified && jsxs("div", { style: { marginTop: "0.5rem" }, children: [
          jsx("p", { style: bodyTextStyle, children: target.degraded ? "⚠ 最近の通知が届いていません (Discord の DM 設定や共通サーバーへの参加を確かめてください)。" : "✓ 通知が届きます。" }),
          jsx(
            "button",
            {
              type: "button",
              disabled: busy,
              style: secondaryButton(busy),
              onClick: () => {
                void run(() => wsClient.sendCommand("login_alert", "remove", { channel }), "通知の宛先を外しました。");
              },
              children: "この宛先への通知をやめる"
            }
          )
        ] })
      ] }, channel);
    })
  ] });
}
export {
  AlertTargetsPanel
};
