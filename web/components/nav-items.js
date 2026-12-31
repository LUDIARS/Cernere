const NAV_GENERAL = [
  { path: "/", label: "データを登録しているサービス" },
  { path: "/profile", label: "自分のデータ" },
  { path: "/data-optout", label: "データの設定" },
  { path: "/devices", label: "端末とログイン" }
];
const NAV_LEADER = [
  { path: "/organizations", label: "組織" }
];
const NAV_ADMIN = [
  { path: "/admin/services", label: "サービス管理" },
  { path: "/organizations", label: "組織の管理" },
  { path: "/admin/access", label: "審査" },
  { path: "/account-recovery", label: "回復" },
  { path: "/oidc-clients", label: "OIDC" },
  { path: "/enterprise", label: "Cloudflare" },
  { path: "/onsite-kiosks", label: "Kiosk" },
  { path: "/admin/workloads", label: "拠点認証" },
  { path: "/admin/discord-bot", label: "Discord Bot" }
];
const ORG_MANAGER_ROLES = ["owner", "admin", "maintainer", "leader"];
function isOrgManagerRole(role) {
  return !!role && ORG_MANAGER_ROLES.includes(role);
}
function navRowsFor({ isAdmin, isOrgManager }) {
  if (isAdmin) return { general: NAV_GENERAL, admin: NAV_ADMIN };
  return { general: isOrgManager ? [...NAV_GENERAL, ...NAV_LEADER] : NAV_GENERAL, admin: [] };
}
export {
  NAV_ADMIN,
  NAV_GENERAL,
  NAV_LEADER,
  ORG_MANAGER_ROLES,
  isOrgManagerRole,
  navRowsFor
};
