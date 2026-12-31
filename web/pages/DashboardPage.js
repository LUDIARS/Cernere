import { Fragment, jsx, jsxs } from "/vendor/jsx.js";
import { useState, useEffect, useCallback } from "/vendor/react.js";
import { useAuth } from "../contexts/AuthContext.js";
import { wsClient } from "../lib/ws-client.js";
import { useIsMobile } from "../hooks/useIsMobile.js";
import {
  ManagedSchemaSharingEditor
} from "../components/ManagedSchemaSharingEditor.js";
import { ProjectLoginSettingsPanel } from "./services/ProjectLoginSettingsPanel.js";
import { ProjectSecretRotationPanel } from "./services/ProjectSecretRotationPanel.js";
function DashboardPage() {
  const { user, wsConnected } = useAuth();
  const isAdmin = user?.role === "admin";
  const isMobile = useIsMobile();
  const [projects, setProjects] = useState([]);
  const [overviews, setOverviews] = useState({});
  const [selected, setSelected] = useState(null);
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState(null);
  const [showRegister, setShowRegister] = useState(false);
  const [jsonInput, setJsonInput] = useState("");
  const [registerResult, setRegisterResult] = useState(null);
  const [templates, setTemplates] = useState([]);
  const [loadingTemplates, setLoadingTemplates] = useState(false);
  const [showEdit, setShowEdit] = useState(false);
  const [editJson, setEditJson] = useState("");
  const fetchProjects = useCallback(async (silent = false) => {
    try {
      if (!silent) setLoading(true);
      if (!silent) setError(null);
      const [list, ov] = await Promise.all([
        wsClient.sendCommand("managed_project", "list"),
        wsClient.sendCommand("managed_project", "overview").catch(() => [])
      ]);
      const map = {};
      for (const o of ov) map[o.key] = o;
      setProjects((prev) => JSON.stringify(prev) === JSON.stringify(list) ? prev : list);
      setOverviews((prev) => JSON.stringify(prev) === JSON.stringify(map) ? prev : map);
    } catch (err) {
      console.error("[Dashboard] Failed to fetch projects:", err);
      if (!silent) setError(err.message);
    } finally {
      if (!silent) setLoading(false);
    }
  }, []);
  useEffect(() => {
    if (!wsConnected) return;
    fetchProjects();
    const id = window.setInterval(() => {
      fetchProjects(true);
    }, 1e4);
    return () => {
      window.clearInterval(id);
    };
  }, [wsConnected, fetchProjects]);
  const selectProject = async (key) => {
    try {
      setError(null);
      const detail = await wsClient.sendCommand("managed_project", "get", { key });
      setSelected(detail);
    } catch (err) {
      setError(err.message);
    }
  };
  const fetchTemplates = useCallback(async () => {
    try {
      setLoadingTemplates(true);
      const result = await wsClient.sendCommand("managed_project", "templates");
      setTemplates(result);
    } catch (err) {
      console.error("[Dashboard] Failed to fetch templates:", err);
    } finally {
      setLoadingTemplates(false);
    }
  }, []);
  const selectTemplate = async (key) => {
    try {
      const def = await wsClient.sendCommand("managed_project", "get_template", { key });
      setJsonInput(JSON.stringify(def, null, 2));
    } catch (err) {
      setError(err.message);
    }
  };
  useEffect(() => {
    if (showRegister && wsConnected) fetchTemplates();
  }, [showRegister, wsConnected, fetchTemplates]);
  const handleRegister = async () => {
    setError(null);
    setRegisterResult(null);
    try {
      const payload = JSON.parse(jsonInput);
      const result = await wsClient.sendCommand("managed_project", "register", payload);
      setRegisterResult(result);
      setShowRegister(false);
      setJsonInput("");
      fetchProjects();
    } catch (err) {
      setError(err.message);
    }
  };
  const handleDelete = async (key) => {
    if (!confirm(`"${key}" を無効化しますか？`)) return;
    try {
      await wsClient.sendCommand("managed_project", "delete", { key });
      setSelected(null);
      fetchProjects();
    } catch (err) {
      setError(err.message);
    }
  };
  const handleOpen = (key) => {
    const popup = window.open("about:blank", "_blank");
    if (!popup) {
      setError("Popup blocked. Please allow popups.");
      return;
    }
    try {
      popup.opener = null;
    } catch {
    }
    setError(null);
    wsClient.sendCommand("managed_project", "open_url", { projectKey: key }).then((result) => {
      popup.location.replace("consentUrl" in result ? result.consentUrl : result.url);
    }).catch((err) => {
      popup.close();
      setError(err.message);
    });
  };
  const startEdit = () => {
    if (!selected) return;
    setEditJson(JSON.stringify(selected.schemaDefinition, null, 2));
    setShowEdit(true);
    setError(null);
  };
  const handleUpdate = async () => {
    if (!selected) return;
    setError(null);
    try {
      const parsed = JSON.parse(editJson);
      parsed.key = selected.key;
      if (parsed.project) parsed.project.key = selected.key;
      await wsClient.sendCommand("managed_project", "update_schema", parsed);
      setShowEdit(false);
      const detail = await wsClient.sendCommand("managed_project", "get", { key: selected.key });
      setSelected(detail);
      fetchProjects();
    } catch (err) {
      setError(err.message);
    }
  };
  const handleSharingUpdate = async (definition) => {
    if (!selected) return;
    setError(null);
    try {
      await wsClient.sendCommand("managed_project", "update_schema", {
        ...definition,
        key: selected.key,
        project: { ...definition.project, key: selected.key }
      });
      const detail = await wsClient.sendCommand(
        "managed_project",
        "get",
        { key: selected.key }
      );
      setSelected(detail);
      await fetchProjects();
    } catch (err) {
      setError(err.message);
      throw err;
    }
  };
  const projectList = jsxs("div", { children: [
    jsxs("div", { style: { display: "flex", justifyContent: "space-between", alignItems: "center", marginBottom: "1rem" }, children: [
      jsx("h2", { style: { fontSize: "1.1rem", fontWeight: 600, margin: 0 }, children: "Projects" }),
      isAdmin && jsx("button", { onClick: () => setShowRegister(!showRegister), style: {
        padding: "0.3rem 0.75rem",
        fontSize: "0.8rem",
        borderRadius: "4px",
        border: "1px solid var(--border)",
        background: "transparent",
        color: "var(--text)",
        cursor: "pointer"
      }, children: showRegister ? "Cancel" : "+ Add" })
    ] }),
    loading ? jsx("p", { style: { color: "var(--text-muted)", fontSize: "0.85rem" }, children: "Loading..." }) : projects.length === 0 ? jsx("p", { style: { color: "var(--text-muted)", fontSize: "0.85rem" }, children: isAdmin ? "Register your first project with + Add" : "No projects available" }) : jsx("div", { style: {
      display: "grid",
      gridTemplateColumns: isMobile ? "1fr" : "repeat(auto-fill, minmax(280px, 1fr))",
      gap: "0.75rem"
    }, children: projects.map((p) => {
      const ov = overviews[p.key];
      const hasUserData = ov !== void 0;
      const connected = p.connectionCount > 0;
      const lastConnTitle = p.lastConnectedAt ? `Last connected: ${new Date(p.lastConnectedAt).toLocaleString()}` : "Never connected via project_credentials";
      return jsxs(
        "div",
        {
          style: {
            padding: "0.75rem 1rem",
            borderRadius: "6px",
            background: "var(--bg-surface)",
            border: "1px solid var(--border)",
            display: "flex",
            flexDirection: "column",
            gap: "0.5rem"
          },
          children: [
            jsxs("div", { style: { display: "flex", justifyContent: "space-between", alignItems: "center", gap: "0.5rem" }, children: [
              jsx("span", { style: { fontSize: "0.95rem", fontWeight: 600, overflow: "hidden", textOverflow: "ellipsis", whiteSpace: "nowrap" }, children: p.name }),
              jsxs("div", { style: { display: "flex", gap: "0.25rem", flexShrink: 0 }, children: [
                !p.isActive && jsx("span", { style: { fontSize: "0.65rem", padding: "0.1rem 0.35rem", borderRadius: "2px", background: "var(--red, #f85149)", color: "#fff" }, children: "off" }),
                p.isActive && jsxs(
                  "span",
                  {
                    title: connected ? `${p.connectionCount} active project_credentials connection(s)` : lastConnTitle,
                    style: {
                      display: "inline-flex",
                      alignItems: "center",
                      gap: "0.25rem",
                      fontSize: "0.65rem",
                      padding: "0.1rem 0.4rem",
                      borderRadius: "2px",
                      background: connected ? "var(--green, #2ea043)" : "transparent",
                      color: connected ? "#fff" : "var(--text-muted)",
                      border: connected ? "none" : "1px solid var(--border)"
                    },
                    children: [
                      jsx(
                        "span",
                        {
                          "aria-hidden": true,
                          style: {
                            display: "inline-block",
                            width: "0.4rem",
                            height: "0.4rem",
                            borderRadius: "50%",
                            background: connected ? "#fff" : "var(--text-muted)"
                          }
                        }
                      ),
                      connected ? `使用中${p.connectionCount > 1 ? ` (${p.connectionCount})` : ""}` : "未接続"
                    ]
                  }
                ),
                p.isActive && hasUserData && jsx(
                  "span",
                  {
                    title: `${ov.filledColumns}/${ov.totalColumns} columns filled`,
                    style: {
                      fontSize: "0.65rem",
                      padding: "0.1rem 0.4rem",
                      borderRadius: "2px",
                      background: "transparent",
                      color: ov.inUse ? "var(--text)" : "var(--text-muted)",
                      border: "1px solid var(--border)"
                    },
                    children: ov.inUse ? "データあり" : "データなし"
                  }
                )
              ] })
            ] }),
            jsx("div", { style: { fontSize: "0.7rem", color: "var(--text-muted)" }, children: p.key }),
            p.description && jsx("div", { style: { fontSize: "0.8rem", color: "var(--text-muted)", overflow: "hidden", textOverflow: "ellipsis", display: "-webkit-box", WebkitLineClamp: 2, WebkitBoxOrient: "vertical", flex: 1 }, children: p.description }),
            jsxs("div", { style: { display: "flex", gap: "0.5rem", marginTop: "auto" }, children: [
              jsx(
                "button",
                {
                  onClick: () => selectProject(p.key),
                  style: {
                    flex: 1,
                    padding: "0.35rem 0.5rem",
                    fontSize: "0.8rem",
                    borderRadius: "4px",
                    border: "1px solid var(--border)",
                    background: "transparent",
                    color: "var(--text)",
                    cursor: "pointer"
                  },
                  children: "詳細"
                }
              ),
              jsx(
                "button",
                {
                  onClick: () => handleOpen(p.key),
                  disabled: !p.isActive,
                  style: {
                    flex: 1,
                    padding: "0.35rem 0.5rem",
                    fontSize: "0.8rem",
                    borderRadius: "4px",
                    border: "1px solid var(--green, #2ea043)",
                    background: p.isActive ? "var(--green, #2ea043)" : "transparent",
                    color: p.isActive ? "#fff" : "var(--text-muted)",
                    cursor: p.isActive ? "pointer" : "not-allowed",
                    opacity: p.isActive ? 1 : 0.5
                  },
                  children: "開く"
                }
              )
            ] })
          ]
        },
        p.key
      );
    }) })
  ] });
  return jsx("div", { style: { height: "100%", width: "100%", overflow: "auto" }, children: jsxs("div", { style: { padding: isMobile ? "1rem" : "1.5rem", width: "100%", minWidth: 0, maxWidth: "1200px", margin: "0 auto" }, children: [
    error && jsx("div", { style: { padding: "0.5rem 0.75rem", marginBottom: "1rem", borderRadius: "4px", background: "rgba(248,81,73,0.1)", border: "1px solid var(--red, #f85149)", fontSize: "0.85rem", color: "var(--red)" }, children: error }),
    registerResult && jsxs("div", { style: { padding: "0.75rem", marginBottom: "1rem", borderRadius: "4px", background: "rgba(46,160,67,0.1)", border: "1px solid var(--green, #2ea043)", fontSize: "0.85rem" }, children: [
      jsx("strong", { children: registerResult.message }),
      jsxs("div", { style: { marginTop: "0.5rem", fontFamily: "monospace", fontSize: "0.8rem" }, children: [
        "Client ID: ",
        registerResult.clientId,
        jsx("br", {}),
        "Client Secret: ",
        registerResult.clientSecret
      ] }),
      jsx("div", { style: { fontSize: "0.75rem", color: "var(--text-muted)", marginTop: "0.25rem" }, children: "Secret is shown only once." })
    ] }),
    showRegister && isAdmin && jsxs("div", { style: { marginBottom: "1.5rem", padding: "1rem", background: "var(--bg-surface)", border: "1px solid var(--border)", borderRadius: "6px" }, children: [
      jsx("h3", { style: { fontSize: "0.9rem", fontWeight: 600, marginBottom: "0.75rem" }, children: "Register Project" }),
      jsxs("div", { style: { marginBottom: "0.75rem" }, children: [
        jsx("label", { style: { display: "block", fontSize: "0.75rem", color: "var(--text-muted)", marginBottom: "0.3rem" }, children: "Service Template" }),
        jsxs(
          "select",
          {
            onChange: (e) => {
              if (e.target.value) selectTemplate(e.target.value);
            },
            defaultValue: "",
            style: {
              width: "100%",
              padding: "0.4rem 0.5rem",
              fontSize: "0.85rem",
              borderRadius: "4px",
              border: "1px solid var(--border)",
              background: "var(--bg)",
              color: "var(--text)"
            },
            children: [
              jsx("option", { value: "", disabled: true, children: "-- Select a service template --" }),
              loadingTemplates ? jsx("option", { disabled: true, children: "Loading..." }) : jsxs(Fragment, { children: [
                templates.map((t) => jsxs("option", { value: t.key, children: [
                  t.name,
                  " — ",
                  t.description || t.key
                ] }, t.key)),
                jsx("option", { value: "_template", children: "+ Blank Template" })
              ] })
            ]
          }
        )
      ] }),
      jsx(
        "textarea",
        {
          value: jsonInput,
          onChange: (e) => setJsonInput(e.target.value),
          placeholder: "Select a template above or paste JSON definition",
          style: { width: "100%", height: "calc(100vh - 380px)", minHeight: "300px", padding: "0.5rem", fontFamily: "monospace", fontSize: "0.8rem", borderRadius: "4px", border: "1px solid var(--border)", background: "var(--bg)", color: "var(--text)", boxSizing: "border-box", resize: "vertical" }
        }
      ),
      jsx("button", { className: "primary", onClick: handleRegister, style: { marginTop: "0.5rem" }, children: "Register" })
    ] }),
    selected ? jsxs("div", { children: [
      jsx(
        "button",
        {
          onClick: () => setSelected(null),
          style: {
            padding: "0.3rem 0.75rem",
            fontSize: "0.8rem",
            borderRadius: "4px",
            border: "1px solid var(--border)",
            background: "transparent",
            color: "var(--text)",
            cursor: "pointer",
            marginBottom: "1rem"
          },
          children: "← Back to projects"
        }
      ),
      jsxs("div", { style: { display: "flex", justifyContent: "space-between", alignItems: "flex-start", marginBottom: "1rem" }, children: [
        jsxs("div", { children: [
          jsx("h2", { style: { fontSize: "1.25rem", fontWeight: 600, margin: 0 }, children: selected.name }),
          jsxs("div", { style: { fontSize: "0.8rem", color: "var(--text-muted)", marginTop: "0.25rem" }, children: [
            jsx("code", { children: selected.key }),
            " · ",
            selected.isActive ? "Active" : "Inactive"
          ] })
        ] }),
        isAdmin && selected.isActive && jsxs("div", { style: { display: "flex", gap: "0.5rem" }, children: [
          jsx("button", { onClick: startEdit, style: {
            padding: "0.3rem 0.75rem",
            fontSize: "0.8rem",
            borderRadius: "4px",
            border: "1px solid var(--border)",
            background: "transparent",
            color: "var(--text)",
            cursor: "pointer"
          }, children: "Edit Schema" }),
          jsx("button", { onClick: () => handleDelete(selected.key), style: {
            padding: "0.3rem 0.75rem",
            fontSize: "0.8rem",
            borderRadius: "4px",
            border: "1px solid var(--red, #f85149)",
            background: "transparent",
            color: "var(--red)",
            cursor: "pointer"
          }, children: "Deactivate" })
        ] })
      ] }),
      showEdit && isAdmin && jsxs("div", { style: { marginBottom: "1rem", padding: "1rem", background: "var(--bg-surface)", border: "1px solid var(--border)", borderRadius: "6px" }, children: [
        jsx("h3", { style: { fontSize: "0.9rem", fontWeight: 600, marginBottom: "0.75rem" }, children: "Edit Schema Definition" }),
        jsx(
          "textarea",
          {
            value: editJson,
            onChange: (e) => setEditJson(e.target.value),
            style: {
              width: "100%",
              height: "calc(100vh - 380px)",
              minHeight: "300px",
              padding: "0.5rem",
              fontFamily: "monospace",
              fontSize: "0.8rem",
              borderRadius: "4px",
              border: "1px solid var(--border)",
              background: "var(--bg)",
              color: "var(--text)",
              boxSizing: "border-box",
              resize: "vertical"
            }
          }
        ),
        jsxs("div", { style: { display: "flex", gap: "0.5rem", marginTop: "0.5rem" }, children: [
          jsx("button", { className: "primary", onClick: handleUpdate, children: "Save" }),
          jsx("button", { onClick: () => {
            setShowEdit(false);
            setError(null);
          }, style: {
            padding: "0.4rem 1rem",
            fontSize: "0.85rem",
            borderRadius: "4px",
            border: "1px solid var(--border)",
            background: "transparent",
            color: "var(--text)",
            cursor: "pointer"
          }, children: "Cancel" })
        ] })
      ] }),
      selected.description && jsx("p", { style: { fontSize: "0.85rem", marginBottom: "1rem" }, children: selected.description }),
      isAdmin && selected.isActive && jsx(
        ManagedSchemaSharingEditor,
        {
          definition: selected.schemaDefinition,
          isMobile,
          projects,
          onSave: handleSharingUpdate
        }
      ),
      isAdmin && selected.isActive && jsx(
        ProjectLoginSettingsPanel,
        {
          definition: selected.schemaDefinition,
          onSave: (definition) => handleSharingUpdate(definition)
        }
      ),
      isAdmin && selected.isActive && jsx(
        ProjectSecretRotationPanel,
        {
          projectKey: selected.key,
          onRotate: () => wsClient.sendCommand(
            "managed_project",
            "rotate_secret",
            { key: selected.key }
          )
        }
      ),
      jsxs("div", { style: { display: "grid", gridTemplateColumns: isMobile ? "1fr" : "1fr 1fr", gap: "1rem" }, children: [
        jsxs("div", { style: { padding: "1rem", background: "var(--bg-surface)", border: "1px solid var(--border)", borderRadius: "6px" }, children: [
          jsx("h3", { style: { fontSize: "0.85rem", fontWeight: 600, marginBottom: "0.5rem" }, children: "Connection" }),
          jsxs("div", { style: { fontSize: "0.8rem" }, children: [
            jsx("p", { children: jsx("strong", { children: "Client ID:" }) }),
            jsx("code", { style: { fontSize: "0.75rem", wordBreak: "break-all" }, children: selected.clientId })
          ] }),
          jsxs("div", { style: { fontSize: "0.75rem", color: "var(--text-muted)", marginTop: "0.5rem" }, children: [
            "Created: ",
            new Date(selected.createdAt).toLocaleString()
          ] })
        ] }),
        jsxs("div", { style: { padding: "1rem", background: "var(--bg-surface)", border: "1px solid var(--border)", borderRadius: "6px" }, children: [
          jsx("h3", { style: { fontSize: "0.85rem", fontWeight: 600, marginBottom: "0.5rem" }, children: "User Data Schema" }),
          selected.schemaDefinition?.user_data?.columns ? jsxs("table", { style: { width: "100%", fontSize: "0.8rem", borderCollapse: "collapse" }, children: [
            jsx("thead", { children: jsxs("tr", { style: { borderBottom: "1px solid var(--border)" }, children: [
              jsx("th", { style: { textAlign: "left", padding: "0.25rem", fontWeight: 500 }, children: "Column" }),
              jsx("th", { style: { textAlign: "left", padding: "0.25rem", fontWeight: 500 }, children: "Type" })
            ] }) }),
            jsx("tbody", { children: Object.entries(selected.schemaDefinition.user_data.columns).map(([name, col]) => jsxs("tr", { style: { borderBottom: "1px solid var(--border)" }, children: [
              jsx("td", { style: { padding: "0.25rem" }, children: jsx("code", { children: name }) }),
              jsx("td", { style: { padding: "0.25rem", color: "var(--text-muted)" }, children: col.type })
            ] }, name)) })
          ] }) : jsx("p", { style: { fontSize: "0.8rem", color: "var(--text-muted)" }, children: "No user data columns defined" })
        ] })
      ] })
    ] }) : projectList
  ] }) });
}
export {
  DashboardPage
};
