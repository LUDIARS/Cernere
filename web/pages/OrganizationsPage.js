import { jsx, jsxs } from "/vendor/jsx.js";
import { useState, useEffect, useCallback } from "/vendor/react.js";
import { useAuth } from "../contexts/AuthContext.js";
import { wsClient } from "../lib/ws-client.js";
import { useIsMobile } from "../hooks/useIsMobile.js";
import { GlabMembershipPanel } from "./organizations/GlabMembershipPanel.js";
import { ORG_ROLE_OPTIONS, assignableRoleValues, canEditMember, canManageMembers } from "./organizations/org-roles.js";
function OrganizationsPage() {
  const { user, wsConnected } = useAuth();
  const isAdmin = user?.role === "admin";
  const isMobile = useIsMobile();
  const [orgs, setOrgs] = useState([]);
  const [selectedOrg, setSelectedOrg] = useState(null);
  const [members, setMembers] = useState([]);
  const [presence, setPresence] = useState(new Map());
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState(null);
  const [showCreate, setShowCreate] = useState(false);
  const [newName, setNewName] = useState("");
  const [newSlug, setNewSlug] = useState("");
  const [newDesc, setNewDesc] = useState("");
  const [showAddMember, setShowAddMember] = useState(false);
  const [addUserId, setAddUserId] = useState("");
  const [addRole, setAddRole] = useState("member");
  const [searchQuery, setSearchQuery] = useState("");
  const [searchResults, setSearchResults] = useState([]);
  const [searching, setSearching] = useState(false);
  const actor = isAdmin ? "system_admin" : selectedOrg?.myRole;
  const assignable = assignableRoleValues(actor);
  const roleOptions = ORG_ROLE_OPTIONS.filter((o) => assignable.includes(o.value));
  const fetchOrgs = useCallback(async () => {
    try {
      setLoading(true);
      setError(null);
      const result = await wsClient.sendCommand("organization", "list");
      setOrgs(result);
    } catch (err) {
      setError(err.message);
    } finally {
      setLoading(false);
    }
  }, []);
  useEffect(() => {
    if (wsConnected) fetchOrgs();
  }, [wsConnected, fetchOrgs]);
  useEffect(() => {
    const unsub = wsClient.onMessage((msg) => {
      if (msg.type === "event" && msg.event === "member.presence") {
        const data = msg.payload;
        setPresence((prev) => {
          const next = new Map(prev);
          next.set(data.userId, data.status === "online");
          return next;
        });
      }
    });
    return unsub;
  }, []);
  const selectOrg = async (org) => {
    setSelectedOrg(org);
    setError(null);
    try {
      const [memberList, presenceList] = await Promise.all([
        wsClient.sendCommand("member", "list", { organizationId: org.id }),
        wsClient.sendCommand("organization", "presence", { organizationId: org.id })
      ]);
      setMembers(memberList);
      const m = new Map();
      for (const p of presenceList) m.set(p.userId, p.online);
      setPresence(m);
    } catch (err) {
      setError(err.message);
    }
  };
  const handleCreate = async () => {
    setError(null);
    try {
      await wsClient.sendCommand("organization", "create", {
        name: newName,
        slug: newSlug,
        description: newDesc
      });
      setShowCreate(false);
      setNewName("");
      setNewSlug("");
      setNewDesc("");
      fetchOrgs();
    } catch (err) {
      setError(err.message);
    }
  };
  const handleSearch = useCallback(async (query) => {
    setSearchQuery(query);
    if (query.length < 2) {
      setSearchResults([]);
      return;
    }
    setSearching(true);
    try {
      const results = await wsClient.sendCommand("user", "search", { query });
      const memberIds = new Set(members.map((m) => m.userId));
      setSearchResults(results.filter((u) => !memberIds.has(u.id)));
    } catch {
      setSearchResults([]);
    } finally {
      setSearching(false);
    }
  }, [members]);
  const selectUser = (userId, displayName) => {
    setAddUserId(userId);
    setSearchQuery(displayName);
    setSearchResults([]);
  };
  const handleAddMember = async () => {
    if (!selectedOrg || !addUserId) return;
    setError(null);
    try {
      await wsClient.sendCommand("member", "add", {
        organizationId: selectedOrg.id,
        userId: addUserId,
        role: addRole
      });
      setShowAddMember(false);
      setAddUserId("");
      setAddRole("member");
      setSearchQuery("");
      setSearchResults([]);
      selectOrg(selectedOrg);
    } catch (err) {
      setError(err.message);
    }
  };
  const handleRemoveMember = async (targetUserId) => {
    if (!selectedOrg) return;
    if (!confirm("このメンバーを削除しますか？")) return;
    try {
      await wsClient.sendCommand("member", "remove", {
        organizationId: selectedOrg.id,
        userId: targetUserId
      });
      selectOrg(selectedOrg);
    } catch (err) {
      setError(err.message);
    }
  };
  const handleRoleChange = async (targetUserId, newRole) => {
    if (!selectedOrg) return;
    try {
      await wsClient.sendCommand("member", "update_role", {
        organizationId: selectedOrg.id,
        userId: targetUserId,
        role: newRole
      });
      selectOrg(selectedOrg);
    } catch (err) {
      setError(err.message);
    }
  };
  const orgPicker = jsxs("div", { style: { display: "flex", gap: "0.5rem", padding: "0.75rem", borderBottom: "1px solid var(--border)", background: "var(--bg-surface)" }, children: [
    jsxs(
      "select",
      {
        value: selectedOrg?.id ?? "",
        onChange: (e) => {
          const org = orgs.find((o) => o.id === e.target.value);
          if (org) selectOrg(org);
        },
        style: {
          flex: 1,
          padding: "0.4rem 0.5rem",
          fontSize: "0.85rem",
          borderRadius: "4px",
          border: "1px solid var(--border)",
          background: "var(--bg)",
          color: "var(--text)"
        },
        children: [
          jsx("option", { value: "", disabled: true, children: loading ? "Loading..." : orgs.length === 0 ? "No organizations" : "-- Select an organization --" }),
          orgs.map((org) => jsx("option", { value: org.id, children: org.name }, org.id))
        ]
      }
    ),
    isAdmin && jsx("button", { className: "primary", onClick: () => setShowCreate(!showCreate), style: {
      fontSize: "0.8rem",
      padding: "0.25rem 0.6rem",
      whiteSpace: "nowrap"
    }, children: showCreate ? "Cancel" : "+ Add" })
  ] });
  const sidebar = jsxs("div", { style: { width: 260, borderRight: "1px solid var(--border)", background: "var(--bg-surface)", overflow: "auto" }, children: [
    jsxs("div", { style: { padding: "0.75rem 1rem", borderBottom: "1px solid var(--border)", display: "flex", justifyContent: "space-between", alignItems: "center" }, children: [
      jsx("span", { style: { fontSize: "0.75rem", fontWeight: 600, textTransform: "uppercase", color: "var(--text-muted)" }, children: "My Organizations" }),
      isAdmin && jsx("button", { className: "primary", onClick: () => setShowCreate(!showCreate), style: { fontSize: "0.75rem", padding: "0.15rem 0.5rem" }, children: showCreate ? "Cancel" : "+ Add" })
    ] }),
    loading ? jsx("p", { style: { padding: "1rem", color: "var(--text-muted)", fontSize: "0.8rem" }, children: "Loading..." }) : orgs.length === 0 ? jsx("p", { style: { padding: "1rem", color: "var(--text-muted)", fontSize: "0.8rem" }, children: isAdmin ? "Create your first organization" : "No organizations yet" }) : orgs.map((org) => jsxs(
      "div",
      {
        onClick: () => selectOrg(org),
        style: {
          padding: "0.5rem 1rem",
          cursor: "pointer",
          background: selectedOrg?.id === org.id ? "var(--bg-hover, rgba(255,255,255,0.05))" : "transparent"
        },
        children: [
          jsx("div", { style: { fontSize: "0.85rem", fontWeight: 500 }, children: org.name }),
          jsx("div", { style: { fontSize: "0.7rem", color: "var(--text-muted)" }, children: org.slug })
        ]
      },
      org.id
    ))
  ] });
  return jsxs("div", { style: { display: "flex", flexDirection: isMobile ? "column" : "row", height: "100%", width: "100%" }, children: [
    isMobile ? orgPicker : sidebar,
    jsxs("div", { style: { flex: 1, overflow: "auto", padding: isMobile ? "1rem" : "1.5rem", width: "100%", minWidth: 0 }, children: [
      error && jsx("div", { style: { padding: "0.5rem 0.75rem", marginBottom: "1rem", borderRadius: "4px", background: "rgba(248,81,73,0.1)", border: "1px solid var(--red)", fontSize: "0.85rem", color: "var(--red)" }, children: error }),
      showCreate && isAdmin && jsxs("div", { style: { marginBottom: "1.5rem", padding: "1rem", background: "var(--bg-surface)", border: "1px solid var(--border)", borderRadius: "6px" }, children: [
        jsx("h3", { style: { fontSize: "0.9rem", fontWeight: 600, marginBottom: "0.75rem" }, children: "New Organization" }),
        jsxs("div", { style: { display: "grid", gridTemplateColumns: isMobile ? "1fr" : "1fr 1fr", gap: "0.75rem", marginBottom: "0.75rem" }, children: [
          jsxs("div", { children: [
            jsx("label", { style: labelStyle, children: "Name" }),
            jsx("input", { value: newName, onChange: (e) => setNewName(e.target.value), style: inputStyle, placeholder: "My Organization" })
          ] }),
          jsxs("div", { children: [
            jsx("label", { style: labelStyle, children: "Slug" }),
            jsx("input", { value: newSlug, onChange: (e) => setNewSlug(e.target.value), style: inputStyle, placeholder: "my-org" })
          ] })
        ] }),
        jsxs("div", { style: { marginBottom: "0.75rem" }, children: [
          jsx("label", { style: labelStyle, children: "Description" }),
          jsx("input", { value: newDesc, onChange: (e) => setNewDesc(e.target.value), style: inputStyle, placeholder: "Optional" })
        ] }),
        jsx("button", { className: "primary", onClick: handleCreate, children: "Create" })
      ] }),
      selectedOrg ? jsxs("div", { children: [
        jsx("h2", { style: { fontSize: "1.25rem", fontWeight: 600, margin: "0 0 0.25rem" }, children: selectedOrg.name }),
        jsx("div", { style: { fontSize: "0.8rem", color: "var(--text-muted)", marginBottom: "1.5rem" }, children: selectedOrg.description || selectedOrg.slug }),
        jsxs("div", { style: { display: "flex", justifyContent: "space-between", alignItems: "center", marginBottom: "0.75rem" }, children: [
          jsxs("h3", { style: { fontSize: "1rem", fontWeight: 600, margin: 0 }, children: [
            "Members (",
            members.length,
            ")"
          ] }),
          canManageMembers(actor) && jsx("button", { onClick: () => setShowAddMember(!showAddMember), style: {
            fontSize: "0.8rem",
            padding: "0.25rem 0.5rem",
            borderRadius: "4px",
            border: "1px solid var(--border)",
            background: "transparent",
            color: "var(--text)",
            cursor: "pointer"
          }, children: showAddMember ? "Cancel" : "+ Add Member" })
        ] }),
        showAddMember && jsxs("div", { style: { marginBottom: "1rem", padding: "0.75rem", background: "var(--bg-surface)", border: "1px solid var(--border)", borderRadius: "4px" }, children: [
          jsxs("div", { style: { display: "flex", flexDirection: isMobile ? "column" : "row", gap: "0.5rem", alignItems: isMobile ? "stretch" : "flex-end" }, children: [
            jsxs("div", { style: { flex: 1, position: "relative" }, children: [
              jsx("label", { style: labelStyle, children: "ユーザー検索" }),
              jsx(
                "input",
                {
                  value: searchQuery,
                  onChange: (e) => handleSearch(e.target.value),
                  style: inputStyle,
                  placeholder: "名前・メール・ログインIDで検索..."
                }
              ),
              searchResults.length > 0 && jsx("div", { style: {
                position: "absolute",
                top: "100%",
                left: 0,
                right: 0,
                zIndex: 10,
                background: "var(--bg-surface)",
                border: "1px solid var(--border)",
                borderRadius: "0 0 4px 4px",
                maxHeight: 200,
                overflow: "auto",
                boxShadow: "0 4px 12px rgba(0,0,0,0.3)"
              }, children: searchResults.map((u) => jsxs(
                "div",
                {
                  onClick: () => selectUser(u.id, u.displayName || u.login),
                  style: {
                    padding: "0.5rem 0.75rem",
                    cursor: "pointer",
                    display: "flex",
                    alignItems: "center",
                    gap: "0.5rem",
                    borderBottom: "1px solid var(--border)"
                  },
                  onMouseEnter: (e) => e.currentTarget.style.background = "var(--bg-hover, rgba(255,255,255,0.05))",
                  onMouseLeave: (e) => e.currentTarget.style.background = "transparent",
                  children: [
                    u.avatarUrl && jsx("img", { src: u.avatarUrl, style: { width: 24, height: 24, borderRadius: "50%" } }),
                    jsxs("div", { children: [
                      jsx("div", { style: { fontSize: "0.85rem", fontWeight: 500 }, children: u.displayName || u.login }),
                      jsx("div", { style: { fontSize: "0.7rem", color: "var(--text-muted)" }, children: u.email || u.login })
                    ] })
                  ]
                },
                u.id
              )) }),
              searching && jsx("div", { style: { fontSize: "0.7rem", color: "var(--text-muted)", marginTop: 2 }, children: "検索中..." })
            ] }),
            jsxs("div", { children: [
              jsx("label", { style: labelStyle, children: "Role" }),
              jsx("select", { value: addRole, onChange: (e) => setAddRole(e.target.value), style: { ...inputStyle, width: 130 }, children: roleOptions.map((o) => jsx("option", { value: o.value, children: o.label }, o.value)) })
            ] }),
            jsx("button", { className: "primary", onClick: handleAddMember, disabled: !addUserId, style: { height: 34 }, children: "追加" })
          ] }),
          addUserId && jsxs("div", { style: { fontSize: "0.7rem", color: "var(--text-muted)", marginTop: 4 }, children: [
            "選択: ",
            addUserId.slice(0, 8),
            "..."
          ] })
        ] }),
        jsx("div", { style: { background: "var(--bg-surface)", border: "1px solid var(--border)", borderRadius: "6px" }, children: members.map((m) => {
          const online = presence.get(m.userId) ?? false;
          const isMe = m.userId === user?.id;
          const editable = canEditMember(actor, m.role, isMe);
          return jsxs("div", { style: {
            display: "flex",
            justifyContent: "space-between",
            alignItems: "center",
            padding: "0.75rem 1rem",
            borderBottom: "1px solid var(--border)"
          }, children: [
            jsxs("div", { style: { display: "flex", alignItems: "center", gap: "0.75rem" }, children: [
              jsx("div", { style: {
                width: 8,
                height: 8,
                borderRadius: "50%",
                background: online ? "#2ea043" : "#6e7681",
                flexShrink: 0
              } }),
              jsxs("div", { children: [
                jsxs("div", { style: { fontSize: "0.85rem", fontWeight: 500 }, children: [
                  m.displayName || m.login,
                  isMe && jsx("span", { style: { color: "var(--text-muted)", fontSize: "0.75rem" }, children: " (you)" })
                ] }),
                jsx("div", { style: { fontSize: "0.7rem", color: "var(--text-muted)" }, children: m.email ?? m.userId.slice(0, 8) })
              ] })
            ] }),
            jsxs("div", { style: { display: "flex", alignItems: "center", gap: "0.5rem" }, children: [
              jsx(
                "select",
                {
                  value: m.role,
                  onChange: (e) => handleRoleChange(m.userId, e.target.value),
                  disabled: !editable,
                  style: { fontSize: "0.75rem", padding: "0.15rem 0.4rem", borderRadius: "3px", border: "1px solid var(--border)", background: "var(--bg)", color: "var(--text)" },
                  children: ORG_ROLE_OPTIONS.filter((o) => o.value === m.role || editable && assignable.includes(o.value)).map((o) => jsx("option", { value: o.value, children: o.label }, o.value))
                }
              ),
              editable && jsx("button", { onClick: () => handleRemoveMember(m.userId), style: {
                fontSize: "0.7rem",
                padding: "0.15rem 0.4rem",
                borderRadius: "3px",
                border: "1px solid var(--red)",
                background: "transparent",
                color: "var(--red)",
                cursor: "pointer"
              }, children: "Remove" })
            ] })
          ] }, m.userId);
        }) }),
        canManageMembers(actor) && jsx(GlabMembershipPanel, { organizationId: selectedOrg.id })
      ] }) : jsx("div", { style: { display: "flex", alignItems: "center", justifyContent: "center", height: "100%", color: "var(--text-muted)" }, children: "Select an organization" })
    ] })
  ] });
}
const labelStyle = {
  display: "block",
  fontSize: "0.75rem",
  color: "var(--text-muted)",
  marginBottom: "0.2rem"
};
const inputStyle = {
  width: "100%",
  padding: "0.4rem 0.5rem",
  borderRadius: "4px",
  border: "1px solid var(--border)",
  background: "var(--bg)",
  color: "var(--text)",
  fontSize: "0.85rem",
  boxSizing: "border-box"
};
export {
  OrganizationsPage
};
