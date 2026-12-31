import { jsx, jsxs } from "/vendor/jsx.js";
import { useEffect, useMemo, useState } from "/vendor/react.js";
function activeColumns(definition) {
  return Object.entries(definition.user_data?.columns ?? {}).filter(([, column]) => !column._deleted);
}
function effectiveColumns(share, columns) {
  return columns.filter(([name, column]) => {
    if (share.modules?.length && (!column.module || !share.modules.includes(column.module))) {
      return false;
    }
    return share.columns === void 0 || share.columns.includes(name);
  }).map(([name]) => name);
}
function createDrafts(definition) {
  const columns = activeColumns(definition);
  return (definition.data_sharing ?? []).map((share) => ({
    projectKey: share.project_key,
    access: share.access ?? "read",
    columns: effectiveColumns(share, columns),
    description: share.description ?? ""
  }));
}
function groupColumns(columns) {
  const groups = new Map();
  for (const entry of columns) {
    const moduleName = entry[1].module ?? "default";
    groups.set(moduleName, [...groups.get(moduleName) ?? [], entry]);
  }
  return [...groups.entries()];
}
const panelStyle = {
  marginBottom: "1rem",
  padding: "1rem",
  background: "var(--bg-surface)",
  border: "1px solid var(--border)",
  borderRadius: "6px"
};
const inputStyle = {
  width: "100%",
  padding: "0.4rem 0.5rem",
  fontSize: "0.82rem",
  borderRadius: "4px",
  border: "1px solid var(--border)",
  background: "var(--bg)",
  color: "var(--text)",
  boxSizing: "border-box"
};
function ManagedSchemaSharingEditor({
  definition,
  isMobile,
  projects,
  onSave
}) {
  const columns = useMemo(() => activeColumns(definition), [definition]);
  const columnGroups = useMemo(() => groupColumns(columns), [columns]);
  const [drafts, setDrafts] = useState(() => createDrafts(definition));
  const [saving, setSaving] = useState(false);
  const [message, setMessage] = useState("");
  const [saveFailed, setSaveFailed] = useState(false);
  useEffect(() => {
    setDrafts(createDrafts(definition));
    setMessage("");
    setSaveFailed(false);
  }, [definition]);
  const candidateProjects = projects.filter((project) => project.isActive && project.key !== definition.project.key);
  const availableProjects = projects.filter((project) => project.key !== definition.project.key);
  const usedProjects = new Set(drafts.map((draft) => draft.projectKey));
  const addableProjects = candidateProjects.filter((project) => !usedProjects.has(project.key));
  const duplicateTargets = new Set(
    drafts.map((draft) => draft.projectKey).filter((key, index, values) => key && values.indexOf(key) !== index)
  );
  const invalid = drafts.some((draft) => !draft.projectKey || draft.columns.length === 0 || duplicateTargets.has(draft.projectKey));
  function updateDraft(index, update) {
    setDrafts((current) => current.map((draft, draftIndex) => draftIndex === index ? { ...draft, ...update } : draft));
    setMessage("");
    setSaveFailed(false);
  }
  function toggleColumn(index, columnName) {
    const selected = new Set(drafts[index]?.columns ?? []);
    if (selected.has(columnName)) selected.delete(columnName);
    else selected.add(columnName);
    updateDraft(index, { columns: [...selected] });
  }
  function addGrant() {
    const used = new Set(drafts.map((draft) => draft.projectKey));
    const projectKey = candidateProjects.find((project) => !used.has(project.key))?.key ?? "";
    setDrafts((current) => [
      ...current,
      { projectKey, access: "read", columns: [], description: "" }
    ]);
    setMessage("");
    setSaveFailed(false);
  }
  async function save() {
    if (invalid) return;
    setSaving(true);
    setMessage("");
    setSaveFailed(false);
    try {
      const dataSharing = drafts.map((draft) => ({
        project_key: draft.projectKey,
        access: draft.access,
        columns: draft.columns,
        ...draft.description ? { description: draft.description } : {}
      }));
      await onSave({ ...definition, data_sharing: dataSharing });
      setMessage("参照可能カラムを更新しました。");
    } catch {
      setSaveFailed(true);
      setMessage("参照設定を保存できませんでした。");
    } finally {
      setSaving(false);
    }
  }
  return jsxs("section", { style: panelStyle, children: [
    jsxs("div", { style: {
      display: "flex",
      flexDirection: isMobile ? "column" : "row",
      justifyContent: "space-between",
      alignItems: isMobile ? "stretch" : "center",
      gap: "0.75rem",
      marginBottom: "0.75rem"
    }, children: [
      jsxs("div", { children: [
        jsx("h3", { style: { fontSize: "0.9rem", fontWeight: 600, margin: 0 }, children: "Managed Schema Sharing" }),
        jsx("p", { style: { fontSize: "0.75rem", color: "var(--text-muted)", margin: "0.25rem 0 0" }, children: "共有先プロジェクトが参照できるカラムを管理者が明示的に選択します。" })
      ] }),
      jsx(
        "button",
        {
          onClick: addGrant,
          disabled: addableProjects.length === 0,
          style: {
            padding: "0.35rem 0.75rem",
            fontSize: "0.8rem",
            borderRadius: "4px",
            border: "1px solid var(--border)",
            background: "transparent",
            color: "var(--text)",
            cursor: addableProjects.length ? "pointer" : "not-allowed"
          },
          children: "+ 共有先を追加"
        }
      )
    ] }),
    columns.length === 0 ? jsx("p", { style: { fontSize: "0.8rem", color: "var(--text-muted)" }, children: "共有対象にできる有効なカラムがありません。" }) : drafts.length === 0 ? jsx("p", { style: { fontSize: "0.8rem", color: "var(--text-muted)" }, children: "他プロジェクトへの参照許可はありません。" }) : jsx("div", { style: { display: "grid", gap: "0.75rem" }, children: drafts.map((draft, index) => jsxs(
      "article",
      {
        style: {
          padding: "0.75rem",
          border: `1px solid ${duplicateTargets.has(draft.projectKey) ? "var(--red)" : "var(--border)"}`,
          borderRadius: "6px",
          background: "var(--bg)"
        },
        children: [
          jsxs("div", { style: {
            display: "grid",
            gridTemplateColumns: isMobile ? "1fr" : "minmax(180px, 1fr) 150px auto",
            gap: "0.5rem",
            alignItems: "center"
          }, children: [
            jsxs(
              "select",
              {
                "aria-label": "共有先プロジェクト",
                value: draft.projectKey,
                onChange: (event) => updateDraft(index, { projectKey: event.target.value }),
                style: inputStyle,
                children: [
                  jsx("option", { value: "", children: "共有先を選択" }),
                  availableProjects.map((project) => jsxs("option", { value: project.key, children: [
                    project.name,
                    " (",
                    project.key,
                    ")",
                    project.isActive ? "" : " — inactive"
                  ] }, project.key))
                ]
              }
            ),
            jsxs(
              "select",
              {
                "aria-label": "共有アクセス",
                value: draft.access,
                onChange: (event) => updateDraft(index, {
                  access: event.target.value
                }),
                style: inputStyle,
                children: [
                  jsx("option", { value: "read", children: "参照のみ" }),
                  jsx("option", { value: "readwrite", children: "参照・更新" })
                ]
              }
            ),
            jsx(
              "button",
              {
                onClick: () => setDrafts((current) => current.filter((_, draftIndex) => draftIndex !== index)),
                style: {
                  padding: "0.35rem 0.65rem",
                  fontSize: "0.78rem",
                  borderRadius: "4px",
                  border: "1px solid var(--red, #f85149)",
                  background: "transparent",
                  color: "var(--red, #f85149)",
                  cursor: "pointer"
                },
                children: "削除"
              }
            )
          ] }),
          jsx("div", { style: { display: "grid", gap: "0.65rem", marginTop: "0.75rem" }, children: columnGroups.map(([moduleName, moduleColumns]) => jsxs(
            "fieldset",
            {
              style: {
                border: "1px solid var(--border)",
                borderRadius: "4px",
                padding: "0.5rem 0.65rem 0.65rem"
              },
              children: [
                jsx("legend", { style: { fontSize: "0.72rem", color: "var(--text-muted)", padding: "0 0.25rem" }, children: moduleName }),
                jsx("div", { style: {
                  display: "grid",
                  gridTemplateColumns: isMobile ? "1fr" : "repeat(auto-fit, minmax(210px, 1fr))",
                  gap: "0.4rem 0.75rem"
                }, children: moduleColumns.map(([columnName, column]) => jsxs(
                  "label",
                  {
                    title: column.description,
                    style: { display: "flex", alignItems: "center", gap: "0.45rem", fontSize: "0.78rem" },
                    children: [
                      jsx(
                        "input",
                        {
                          type: "checkbox",
                          checked: draft.columns.includes(columnName),
                          onChange: () => toggleColumn(index, columnName)
                        }
                      ),
                      jsx("code", { children: columnName }),
                      jsx("span", { style: { color: "var(--text-muted)", fontSize: "0.7rem" }, children: column.type })
                    ]
                  },
                  columnName
                )) })
              ]
            },
            moduleName
          )) }),
          draft.columns.length === 0 && jsx("p", { style: { color: "var(--red)", fontSize: "0.72rem", margin: "0.5rem 0 0" }, children: "参照を許可するカラムを1つ以上選択してください。" }),
          duplicateTargets.has(draft.projectKey) && jsx("p", { style: { color: "var(--red)", fontSize: "0.72rem", margin: "0.5rem 0 0" }, children: "同じ共有先は1件にまとめてください。" })
        ]
      },
      `${draft.projectKey}-${index}`
    )) }),
    jsxs("div", { style: { display: "flex", alignItems: "center", gap: "0.75rem", marginTop: "0.75rem" }, children: [
      jsx(
        "button",
        {
          className: "primary",
          onClick: save,
          disabled: saving || invalid,
          style: { opacity: saving || invalid ? 0.5 : 1 },
          children: saving ? "保存中..." : "参照設定を保存"
        }
      ),
      message && jsx(
        "span",
        {
          role: saveFailed ? "alert" : "status",
          style: { color: saveFailed ? "var(--red)" : "var(--green)", fontSize: "0.78rem" },
          children: message
        }
      )
    ] })
  ] });
}
export {
  ManagedSchemaSharingEditor
};
