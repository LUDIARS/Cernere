import { jsx, jsxs } from "/vendor/jsx.js";
import { Link, Outlet, useLocation } from "/vendor/router.js";
import { useAuth } from "../contexts/AuthContext.js";
import { useIsMobile } from "../hooks/useIsMobile.js";
import { useIsOrgManager } from "../hooks/useIsOrgManager.js";
import { navRowsFor } from "./nav-items.js";
function AppLayout() {
  const { user, wsConnected, logout } = useAuth();
  const location = useLocation();
  const isMobile = useIsMobile();
  const isAdmin = user?.role === "admin";
  const isOrgManager = useIsOrgManager(wsConnected && !isAdmin);
  const rows = navRowsFor({ isAdmin, isOrgManager });
  const statusBadge = jsx("span", { style: {
    fontSize: "0.65rem",
    padding: "0.1rem 0.4rem",
    borderRadius: "3px",
    background: wsConnected ? "var(--green, #2ea043)" : "var(--yellow, #d29922)",
    color: "#fff"
  }, children: wsConnected ? "connected" : "connecting..." });
  const userBlock = user && jsx("span", { style: { color: "var(--text-muted)", fontSize: "0.75rem" }, children: user.name });
  const logoutButton = jsx("button", { onClick: logout, style: {
    padding: "0.2rem 0.6rem",
    fontSize: "0.75rem",
    borderRadius: "4px",
    border: "1px solid var(--border)",
    background: "transparent",
    color: "var(--text)",
    cursor: "pointer"
  }, children: "Logout" });
  const navRow = (items, label) => jsxs("div", { "aria-label": label, style: {
    display: "flex",
    alignItems: "center",
    gap: "0.5rem",
    fontSize: "0.8rem",
    flexWrap: "wrap"
  }, children: [
    label && jsx("span", { style: { color: "var(--text-muted)", fontSize: "0.7rem" }, children: label }),
    items.map((item) => jsx(
      Link,
      {
        to: item.path,
        style: {
          padding: "0.25rem 0.6rem",
          borderRadius: "4px",
          textDecoration: "none",
          color: location.pathname === item.path ? "var(--text)" : "var(--text-muted)",
          background: location.pathname === item.path ? "var(--bg-hover, rgba(255,255,255,0.05))" : "transparent",
          fontWeight: location.pathname === item.path ? 600 : 400
        },
        children: item.label
      },
      item.path + item.label
    ))
  ] });
  const navMenu = jsxs("div", { style: { display: "flex", flexDirection: "column", gap: "0.25rem" }, children: [
    navRow(rows.general),
    rows.admin.length > 0 && navRow(rows.admin, "管理者")
  ] });
  return jsxs("div", { style: {
    minHeight: "100dvh",
    width: "100%",
    maxWidth: "100vw",
    background: "var(--bg)",
    display: "flex",
    flexDirection: "column",
    overflowX: "hidden"
  }, children: [
    isMobile ? jsxs("div", { style: {
      display: "flex",
      flexDirection: "column",
      borderBottom: "1px solid var(--border)",
      background: "var(--bg-surface)",
      flexShrink: 0
    }, children: [
      jsxs("div", { style: {
        display: "flex",
        alignItems: "center",
        justifyContent: "space-between",
        padding: "0.4rem 0.75rem",
        gap: "0.5rem"
      }, children: [
        jsxs("div", { style: { display: "flex", alignItems: "center", gap: "0.5rem", minWidth: 0 }, children: [
          jsx(Link, { to: "/", style: { textDecoration: "none", color: "var(--text)" }, children: jsx("span", { style: { fontSize: "1rem", fontWeight: 700 }, children: "Cernere" }) }),
          statusBadge
        ] }),
        jsxs("div", { style: { display: "flex", alignItems: "center", gap: "0.5rem", minWidth: 0 }, children: [
          userBlock,
          logoutButton
        ] })
      ] }),
      jsx("div", { style: {
        padding: "0.25rem 0.75rem 0.4rem",
        borderTop: "1px solid var(--border)"
      }, children: navMenu })
    ] }) : jsxs("div", { style: {
      display: "flex",
      justifyContent: "space-between",
      alignItems: "center",
      padding: "0.5rem 1.5rem",
      borderBottom: "1px solid var(--border)",
      background: "var(--bg-surface)",
      flexShrink: 0
    }, children: [
      jsxs("div", { style: { display: "flex", alignItems: "center", gap: "1rem" }, children: [
        jsx(Link, { to: "/", style: { textDecoration: "none", color: "var(--text)" }, children: jsx("span", { style: { fontSize: "1rem", fontWeight: 700 }, children: "Cernere" }) }),
        statusBadge
      ] }),
      jsxs("div", { style: { display: "flex", alignItems: "center", gap: "0.5rem" }, children: [
        navMenu,
        userBlock && jsx("span", { style: { marginLeft: "0.5rem" }, children: userBlock }),
        jsx("span", { style: { marginLeft: "0.25rem" }, children: logoutButton })
      ] })
    ] }),
    jsx("div", { style: { flex: 1, overflow: "auto" }, children: jsx(Outlet, {}) })
  ] });
}
export {
  AppLayout
};
