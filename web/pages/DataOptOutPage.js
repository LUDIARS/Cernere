import { jsx, jsxs } from "/vendor/jsx.js";
import { useState, useEffect, useCallback } from "/vendor/react.js";
import { Link } from "/vendor/router.js";
import { optouts, managedProjects } from "../lib/api.js";
import { ServicePermissionsSection } from "./ServicePermissionsSection.js";
const CORE_DATA_CATEGORIES = [
  {
    serviceId: "core",
    serviceName: "Cernere コアプロファイル",
    categoryKey: "personality",
    label: "パーソナリティデータ",
    description: "役割、自己紹介、得意分野、趣味などのプロフィール情報",
    fields: ["roleTitle", "bio", "expertise", "hobbies"]
  }
];
function DataOptOutPage() {
  const [currentOptOuts, setCurrentOptOuts] = useState([]);
  const [projectData, setProjectData] = useState([]);
  const [loading, setLoading] = useState(true);
  const [processing, setProcessing] = useState(null);
  const [message, setMessage] = useState("");
  const refresh = useCallback(async () => {
    try {
      const [opts, projs] = await Promise.all([
        optouts.list(),
        managedProjects.myDataAll().catch(() => [])
      ]);
      setCurrentOptOuts(opts);
      setProjectData(projs);
    } finally {
      setLoading(false);
    }
  }, []);
  useEffect(() => {
    refresh();
  }, [refresh]);
  const isOptedOut = useCallback(
    (serviceId, categoryKey) => currentOptOuts.some(
      (o) => o.serviceId === serviceId && o.categoryKey === categoryKey
    ),
    [currentOptOuts]
  );
  const getOptOutDate = useCallback(
    (serviceId, categoryKey) => {
      const o = currentOptOuts.find(
        (o2) => o2.serviceId === serviceId && o2.categoryKey === categoryKey
      );
      return o ? new Date(o.optedOutAt).toLocaleString("ja-JP") : null;
    },
    [currentOptOuts]
  );
  const handleOptOut = useCallback(
    async (serviceId, categoryKey, label, fields) => {
      const key = `${serviceId}:${categoryKey}`;
      if (!window.confirm(
        `「${label}」のデータをオプトアウトしますか？

以降このカテゴリへのデータ書き込みがブロックされます。`
      )) return;
      setProcessing(key);
      setMessage("");
      try {
        await optouts.create({ serviceId, categoryKey, fields });
        setMessage(`「${label}」をオプトアウトしました。`);
        await refresh();
      } catch (e) {
        setMessage(e instanceof Error ? e.message : "オプトアウトに失敗しました");
      } finally {
        setProcessing(null);
      }
    },
    [refresh]
  );
  const handleRevoke = useCallback(
    async (serviceId, categoryKey, label) => {
      const key = `${serviceId}:${categoryKey}`;
      setProcessing(key);
      setMessage("");
      try {
        await optouts.remove({ serviceId, categoryKey });
        setMessage(`「${label}」のオプトアウトを撤回しました。`);
        await refresh();
      } catch (e) {
        setMessage(e instanceof Error ? e.message : "撤回に失敗しました");
      } finally {
        setProcessing(null);
      }
    },
    [refresh]
  );
  if (loading) {
    return jsx("div", { style: { display: "flex", alignItems: "center", justifyContent: "center", minHeight: "100vh" }, children: jsx("span", { style: { color: "var(--text-muted)" }, children: "Loading..." }) });
  }
  return jsx("div", { style: { minHeight: "100vh", background: "var(--bg)", padding: "2rem" }, children: jsxs("div", { style: { maxWidth: 720, margin: "0 auto" }, children: [
    jsxs("div", { style: { display: "flex", alignItems: "center", justifyContent: "space-between", marginBottom: "1.5rem" }, children: [
      jsx("h1", { style: { fontSize: "1.25rem", fontWeight: 600 }, children: "サービスの権限" }),
      jsxs("div", { style: { display: "flex", gap: "0.75rem" }, children: [
        jsx(Link, { to: "/profile", style: { fontSize: "0.875rem" }, children: "← プロファイル" }),
        jsx(Link, { to: "/", style: { fontSize: "0.875rem" }, children: "ダッシュボード" })
      ] })
    ] }),
    jsx(ServicePermissionsSection, {}),
    jsxs("div", { style: { background: "var(--bg-surface)", border: "1px solid var(--border)", borderRadius: "var(--radius)", padding: "1.5rem", marginBottom: "1rem" }, children: [
      jsx("h2", { style: { fontSize: "1rem", fontWeight: 600, marginBottom: "0.5rem", color: "var(--text-muted)" }, children: "データオプトアウトについて" }),
      jsx("p", { style: { fontSize: "0.85rem", color: "var(--text-muted)", lineHeight: 1.7 }, children: "各データカテゴリ・モジュールごとにオプトアウトできます。 オプトアウトすると該当カテゴリへの書き込みがブロックされ、 既存データは削除されます。オプトアウトを撤回すると書き込みが再度可能になりますが、 削除済みのデータは復元されません。" })
    ] }),
    message && jsx("div", { style: {
      padding: "0.75rem 1rem",
      marginBottom: "1rem",
      borderRadius: "var(--radius)",
      fontSize: "0.85rem",
      background: message.includes("失敗") ? "rgba(248, 81, 73, 0.1)" : "rgba(63, 185, 80, 0.1)",
      color: message.includes("失敗") ? "var(--red)" : "var(--green)",
      border: `1px solid ${message.includes("失敗") ? "var(--red)" : "var(--green)"}`
    }, children: message }),
    jsxs("section", { style: { background: "var(--bg-surface)", border: "1px solid var(--border)", borderRadius: "var(--radius)", padding: "1.5rem", marginBottom: "1rem" }, children: [
      jsx("h2", { style: { fontSize: "1rem", fontWeight: 600, marginBottom: "1rem", color: "var(--text-muted)" }, children: "Cernere コアプロファイル" }),
      CORE_DATA_CATEGORIES.map((cat) => {
        const opted = isOptedOut(cat.serviceId, cat.categoryKey);
        const optedDate = getOptOutDate(cat.serviceId, cat.categoryKey);
        const key = `${cat.serviceId}:${cat.categoryKey}`;
        const isProcessing = processing === key;
        return jsx(
          CategoryCard,
          {
            label: cat.label,
            description: cat.description,
            fieldsText: `対象フィールド: ${cat.fields.join(", ")}`,
            opted,
            optedDate,
            isProcessing,
            onOptOut: () => handleOptOut(cat.serviceId, cat.categoryKey, cat.label, cat.fields),
            onRevoke: () => handleRevoke(cat.serviceId, cat.categoryKey, cat.label)
          },
          key
        );
      })
    ] }),
    jsxs("section", { style: { background: "var(--bg-surface)", border: "1px solid var(--border)", borderRadius: "var(--radius)", padding: "1.5rem", marginBottom: "1rem" }, children: [
      jsx("h2", { style: { fontSize: "1rem", fontWeight: 600, marginBottom: "1rem", color: "var(--text-muted)" }, children: "プロジェクト" }),
      projectData.length === 0 ? jsx("p", { style: { fontSize: "0.85rem", color: "var(--text-muted)" }, children: "登録済みプロジェクトはありません。" }) : projectData.map((proj) => {
        const modules = groupByModule(proj.schema);
        return jsxs("div", { style: { marginBottom: "1rem", borderTop: "1px solid var(--border)", paddingTop: "1rem" }, children: [
          jsxs("div", { style: { marginBottom: "0.75rem" }, children: [
            jsx("strong", { style: { fontSize: "1rem" }, children: proj.projectName }),
            jsx("span", { style: { marginLeft: "0.5rem", fontSize: "0.75rem", color: "var(--text-muted)" }, children: jsx("code", { children: proj.projectKey }) })
          ] }),
          Object.keys(modules).length === 0 ? jsx("p", { style: { fontSize: "0.8rem", color: "var(--text-muted)" }, children: "データ項目が定義されていません。" }) : Object.entries(modules).map(([moduleName, cols]) => {
            const moduleKey = `module:${moduleName}`;
            const opted = isOptedOut(proj.projectKey, moduleKey);
            const optedDate = getOptOutDate(proj.projectKey, moduleKey);
            const procKey = `${proj.projectKey}:${moduleKey}`;
            const isProcessing = processing === procKey;
            return jsx(
              CategoryCard,
              {
                label: moduleName || "未分類",
                description: `保持データ: ${cols.map((c) => c.name).join(", ")}`,
                fieldsText: renderCurrentData(cols, proj.data),
                opted,
                optedDate,
                isProcessing,
                onOptOut: () => handleOptOut(proj.projectKey, moduleKey, `${proj.projectName} / ${moduleName}`),
                onRevoke: () => handleRevoke(proj.projectKey, moduleKey, `${proj.projectName} / ${moduleName}`)
              },
              procKey
            );
          })
        ] }, proj.projectKey);
      })
    ] })
  ] }) });
}
function groupByModule(schema) {
  const modules = {};
  for (const [name, col] of Object.entries(schema)) {
    const mod = col.module ?? "default";
    if (!modules[mod]) modules[mod] = [];
    modules[mod].push({ name, type: col.type, description: col.description });
  }
  return modules;
}
function renderCurrentData(cols, data) {
  if (!data) return "現在の値: (未保存)";
  const parts = [];
  for (const c of cols) {
    const v = data[c.name];
    if (v !== void 0 && v !== null) {
      const display = typeof v === "object" ? JSON.stringify(v) : String(v);
      parts.push(`${c.name}=${display.length > 30 ? display.slice(0, 30) + "..." : display}`);
    }
  }
  return parts.length > 0 ? `現在の値: ${parts.join(" / ")}` : "現在の値: (未保存)";
}
function CategoryCard(props) {
  const { label, description, fieldsText, opted, optedDate, isProcessing, onOptOut, onRevoke } = props;
  return jsxs("div", { style: {
    padding: "1rem",
    marginBottom: "0.75rem",
    borderRadius: "var(--radius)",
    border: `1px solid ${opted ? "var(--red)" : "var(--border)"}`,
    background: opted ? "rgba(248, 81, 73, 0.05)" : "transparent"
  }, children: [
    jsxs("div", { style: { display: "flex", alignItems: "center", justifyContent: "space-between", marginBottom: "0.5rem" }, children: [
      jsxs("div", { children: [
        jsx("strong", { style: { fontSize: "0.95rem" }, children: label }),
        opted && jsx("span", { style: {
          marginLeft: "0.5rem",
          fontSize: "0.7rem",
          padding: "0.1rem 0.4rem",
          borderRadius: "8px",
          background: "rgba(248, 81, 73, 0.15)",
          color: "var(--red)",
          fontWeight: 600
        }, children: "オプトアウト済み" })
      ] }),
      jsx("div", { children: opted ? jsx("button", { onClick: onRevoke, disabled: isProcessing, style: {
        fontSize: "0.8rem",
        padding: "0.3rem 0.75rem",
        borderRadius: "var(--radius)",
        border: "1px solid var(--border)",
        background: "var(--bg-surface)",
        color: "var(--text)",
        cursor: isProcessing ? "wait" : "pointer"
      }, children: isProcessing ? "処理中..." : "撤回" }) : jsx(
        "button",
        {
          onClick: onOptOut,
          disabled: isProcessing,
          className: "danger",
          style: { fontSize: "0.8rem", padding: "0.3rem 0.75rem" },
          children: isProcessing ? "処理中..." : "オプトアウト"
        }
      ) })
    ] }),
    jsx("p", { style: { fontSize: "0.8rem", color: "var(--text-muted)", margin: 0 }, children: description }),
    opted && optedDate && jsxs("p", { style: { fontSize: "0.75rem", color: "var(--text-muted)", margin: "0.25rem 0 0 0" }, children: [
      "オプトアウト日時: ",
      optedDate
    ] }),
    fieldsText && jsx("p", { style: { fontSize: "0.75rem", color: "var(--text-muted)", margin: "0.25rem 0 0 0" }, children: fieldsText })
  ] });
}
export {
  DataOptOutPage
};
