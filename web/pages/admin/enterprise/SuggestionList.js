import { jsx, jsxs } from "/vendor/jsx.js";
function SuggestionList({ connection, configuration, busy, save }) {
  const suggestions = (configuration.suggestions ?? []).filter((s) => s.projectKey === connection.projectKey);
  if (suggestions.length === 0) return null;
  return jsxs("section", { style: { marginTop: "1.5rem" }, children: [
    jsx("h3", { children: "対応付けの提案" }),
    jsx("p", { children: "Cloudflare 経由でログインしたものの、まだ対応付けの無い組織メンバーです。本人であることを確かめてから確定してください。" }),
    jsx("ul", { style: { listStyle: "none", padding: 0 }, children: suggestions.map((s) => jsxs("li", { style: { borderTop: "1px solid var(--border)", padding: "0.5rem 0" }, children: [
      jsx("strong", { children: s.name || s.userId }),
      jsxs("span", { style: { color: "var(--text-muted)" }, children: [
        " — 最初: ",
        new Date(s.firstSeenAt).toLocaleString(),
        " / 最後: ",
        new Date(s.lastSeenAt).toLocaleString()
      ] }),
      jsx(
        "button",
        {
          style: { marginLeft: "0.75rem" },
          disabled: busy,
          onClick: () => void save("accept_suggestion", { projectKey: s.projectKey, userId: s.userId, subjectHash: s.subjectHash }),
          children: "確定する"
        }
      )
    ] }, s.subjectHash)) })
  ] });
}
export {
  SuggestionList
};
