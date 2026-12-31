import { jsx, jsxs } from "/vendor/jsx.js";
import { useCallback, useEffect, useState } from "/vendor/react.js";
import { Link } from "/vendor/router.js";
import { useAuth } from "../../contexts/AuthContext.js";
import { managedProjects } from "../../lib/api.js";
import { wsClient } from "../../lib/ws-client.js";
import { bodyTextStyle, messageStyle, pageStyle, panelStyle, panelTitleStyle } from "../../components/security/panel-styles.js";
import { formatDataValue, registeredServices } from "./registered-services.js";
function RegisteredServicesPage() {
  const { wsConnected } = useAuth();
  const [services, setServices] = useState(null);
  const [error, setError] = useState("");
  const [openKey, setOpenKey] = useState(null);
  const [detail, setDetail] = useState({});
  const [detailError, setDetailError] = useState("");
  const load = useCallback(async () => {
    setError("");
    try {
      const ov = await wsClient.sendCommand("managed_project", "overview");
      setServices(registeredServices(ov));
    } catch (e) {
      setServices(null);
      setError(`サービスの一覧を読み込めませんでした: ${e.message}`);
    }
  }, []);
  useEffect(() => {
    if (wsConnected) void load();
  }, [wsConnected, load]);
  const toggle = async (key) => {
    if (openKey === key) {
      setOpenKey(null);
      return;
    }
    setOpenKey(key);
    setDetailError("");
    if (detail[key]) return;
    try {
      const data = await managedProjects.myData(key);
      setDetail((prev) => ({ ...prev, [key]: data }));
    } catch (e) {
      setDetailError(`登録データを読み込めませんでした: ${e.message}`);
    }
  };
  return jsxs("main", { style: pageStyle, children: [
    jsx("h1", { style: { fontSize: "1.4rem", fontWeight: 700 }, children: "データを登録しているサービス" }),
    jsxs("p", { style: bodyTextStyle, children: [
      "あなたのデータが Cernere に登録されているサービスです。渡すデータを止めたいときは",
      jsx(Link, { to: "/data-optout", children: "データの設定" }),
      " から変更できます。 各サービスが自分の中だけに持っているデータは、ここには出ません。"
    ] }),
    error && jsxs("div", { role: "alert", style: messageStyle(true), children: [
      error,
      " ",
      jsx("button", { type: "button", onClick: () => {
        void load();
      }, children: "再読み込み" })
    ] }),
    !wsConnected && jsx("p", { role: "status", style: bodyTextStyle, children: "接続しています…" }),
    services && services.length === 0 && jsx("p", { style: bodyTextStyle, children: "データを登録しているサービスはまだありません。" }),
    services?.map((svc) => jsxs("div", { style: panelStyle, children: [
      jsx("h2", { style: panelTitleStyle, children: svc.name }),
      svc.description && jsx("p", { style: bodyTextStyle, children: svc.description }),
      jsxs("p", { style: bodyTextStyle, children: [
        "登録されている項目: ",
        svc.filledColumns,
        " / ",
        svc.totalColumns
      ] }),
      jsx("button", { type: "button", onClick: () => {
        void toggle(svc.key);
      }, "aria-expanded": openKey === svc.key, children: openKey === svc.key ? "閉じる" : "登録データを見る" }),
      " ",
      jsx(Link, { to: "/data-optout", children: "データの設定" }),
      openKey === svc.key && detailError && jsx("div", { role: "alert", style: messageStyle(true), children: detailError }),
      openKey === svc.key && detail[svc.key] && jsx("dl", { style: { ...bodyTextStyle, marginTop: "0.75rem" }, children: Object.entries(detail[svc.key].schema).map(([column, def]) => jsxs("div", { style: { display: "flex", gap: "0.5rem" }, children: [
        jsx("dt", { style: { fontWeight: 600 }, children: def.description || column }),
        jsx("dd", { style: { margin: 0 }, children: formatDataValue(detail[svc.key].data?.[column]) })
      ] }, column)) })
    ] }, svc.key))
  ] });
}
export {
  RegisteredServicesPage
};
