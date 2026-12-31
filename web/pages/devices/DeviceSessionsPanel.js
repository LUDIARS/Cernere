import { jsx, jsxs } from "/vendor/jsx.js";
import { useCallback, useEffect, useState } from "/vendor/react.js";
import { useAuth } from "../../contexts/AuthContext.js";
import { wsClient } from "../../lib/ws-client.js";
import { panelStyle, panelTitleStyle } from "../../components/security/panel-styles.js";
function DeviceSessionsPanel() {
  const { wsConnected, logout } = useAuth();
  const [devices, setDevices] = useState([]);
  const [enabled, setEnabled] = useState(true);
  const [currentDeviceId, setCurrentDeviceId] = useState();
  const [error, setError] = useState("");
  const [busy, setBusy] = useState(false);
  const load = useCallback(async () => {
    const data = await wsClient.sendCommand("device_session", "list", {});
    setEnabled(data.enabled);
    setCurrentDeviceId(data.currentDeviceId);
    setDevices(data.devices);
  }, []);
  useEffect(() => {
    if (wsConnected) void load().catch((e) => setError(String(e)));
  }, [wsConnected, load]);
  async function revoke(deviceId) {
    setBusy(true);
    setError("");
    try {
      await wsClient.sendCommand("device_session", deviceId ? "revoke" : "revoke_all", deviceId ? { deviceId } : {});
      if (!deviceId || deviceId === currentDeviceId) await logout().catch(() => {
      });
      else await load();
    } catch (e) {
      setError(e instanceof Error ? e.message : "端末の失効に失敗しました。");
    } finally {
      setBusy(false);
    }
  }
  return jsxs("section", { style: panelStyle, children: [
    jsx("h2", { style: panelTitleStyle, children: "ログイン中の端末" }),
    jsx("p", { children: "パスキーでログインを保持しているブラウザです。端末を失効してもパスキーは削除されません。" }),
    error && jsx("p", { role: "alert", children: error }),
    !enabled && jsx("p", { children: "端末のログイン保持は現在有効になっていません。通常のログインは引き続き利用できます。" }),
    !wsConnected && jsx("p", { role: "status", children: "接続しています…" }),
    devices.length === 0 && wsConnected && jsx("p", { children: "保持中の端末セッションはありません。" }),
    jsx("ul", { children: devices.map((device, index) => jsxs("li", { style: { marginBottom: "1rem" }, children: [
      jsxs("strong", { children: [
        device.clientKind === "browser" ? "ブラウザ" : "アプリ",
        " ",
        index + 1,
        device.deviceId === currentDeviceId ? "（使用中）" : ""
      ] }),
      jsxs("p", { children: [
        "登録: ",
        new Date(device.createdAt).toLocaleString(),
        " / 最終利用: ",
        new Date(device.lastUsedAt).toLocaleString()
      ] }),
      jsxs("p", { children: [
        "有効期限: ",
        new Date(device.expiresAt).toLocaleString()
      ] }),
      jsx("button", { disabled: busy || !wsConnected, onClick: () => void revoke(device.deviceId), children: "この端末を失効" })
    ] }, device.deviceId)) }),
    jsx("p", { children: "全端末からログアウトすると、通常のログインや企業 SSO も再認証が必要になります。" }),
    jsx("button", { disabled: busy || !wsConnected, onClick: () => void revoke(), children: "再認証して全端末からログアウト" })
  ] });
}
export {
  DeviceSessionsPanel
};
