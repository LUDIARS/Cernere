import { Fragment, jsx, jsxs } from "/vendor/jsx.js";
import { audienceLabel, audienceSource, permissionLabel } from "./consent-labels.js";
const rowStyle = {
  display: "flex",
  gap: "0.6rem",
  alignItems: "flex-start",
  padding: "0.55rem 0",
  borderTop: "1px solid var(--border)",
  fontSize: "0.85rem"
};
const badge = (color) => ({
  fontSize: "0.68rem",
  padding: "0.05rem 0.4rem",
  borderRadius: "8px",
  border: `1px solid ${color}`,
  color,
  whiteSpace: "nowrap"
});
function PermissionRow(props) {
  const { permission, checked, locked, onToggle } = props;
  return jsxs("li", { style: rowStyle, children: [
    jsx(
      "input",
      {
        type: "checkbox",
        "aria-label": permissionLabel(permission),
        checked,
        disabled: locked,
        onChange: (e) => onToggle?.(permission.key, e.target.checked),
        style: { width: "1rem", height: "1rem", flex: "0 0 1rem", margin: "0.2rem 0 0", padding: 0 }
      }
    ),
    jsxs("div", { style: { flex: 1, minWidth: 0, overflowWrap: "anywhere" }, children: [
      jsxs("div", { style: { display: "flex", flexWrap: "wrap", alignItems: "baseline", gap: "0.25rem 0.4rem", fontWeight: 600 }, children: [
        jsx("span", { style: { minWidth: 0 }, children: permissionLabel(permission) }),
        permission.sharedBeyondSelf && jsx("span", { style: badge("var(--red)"), title: "あなた以外も読めます", children: "他の人も読める" }),
        permission.isNew && jsx("span", { style: badge("var(--accent)"), children: "新規" })
      ] }),
      jsxs("div", { style: { color: "var(--text-muted)", fontSize: "0.78rem", marginTop: "0.15rem" }, children: [
        "目的: ",
        permission.purpose ?? "サービスが目的を申告していません"
      ] }),
      jsxs("div", { style: { color: "var(--text-muted)", fontSize: "0.78rem", marginTop: "0.15rem" }, children: [
        "誰が読めるか: ",
        permission.visibleTo.length === 0 ? permission.key === "identity.basic" ? "このサービス" : "サービスが申告していません" : permission.visibleTo.map((v) => `${audienceLabel(v)} (${audienceSource(v)})`).join(" / ")
      ] }),
      permission.privacyDependent && jsx("div", { style: { color: "var(--text-muted)", fontSize: "0.75rem", marginTop: "0.15rem" }, children: "プロフィールの公開設定が「公開」のときだけ、サービスに渡ります。" })
    ] })
  ] });
}
function PermissionList(props) {
  const { view, selected, onToggle, disabled } = props;
  return jsxs("div", { children: [
    jsx("p", { style: { fontSize: "0.85rem", fontWeight: 600, margin: "0 0 0.25rem" }, children: "必須 (許可しないと利用できません)" }),
    jsx("ul", { style: { listStyle: "none", padding: 0, margin: "0 0 1rem" }, children: view.required.map((p) => jsx(PermissionRow, { permission: p, checked: true, locked: true }, p.key)) }),
    view.recommended.length > 0 && jsxs(Fragment, { children: [
      jsx("p", { style: { fontSize: "0.85rem", fontWeight: 600, margin: "0 0 0.25rem" }, children: "推奨 (外しても利用できます)" }),
      jsx("ul", { style: { listStyle: "none", padding: 0, margin: "0 0 1rem" }, children: view.recommended.map((p) => jsx(PermissionRow, { permission: p, checked: selected.has(p.key), locked: !!disabled, onToggle }, p.key)) })
    ] }),
    !view.declared && jsx("p", { style: { fontSize: "0.75rem", color: "var(--text-muted)" }, children: "このサービスは権限の目的を申告していません。管理者が許可した範囲を推奨として表示しています。" })
  ] });
}
function initialRecommendedSelection(view) {
  return new Set(view.recommended.filter((p) => p.decision === "granted").map((p) => p.key));
}
export {
  PermissionList,
  initialRecommendedSelection
};
