const ORG_ROLE_OPTIONS = [
  { value: "owner", label: "Owner" },
  { value: "admin", label: "Admin" },
  { value: "maintainer", label: "Maintainer" },
  { value: "leader", label: "リーダー" },
  { value: "member", label: "Member" }
];
const RANK = { system_admin: 5, owner: 4, admin: 3, maintainer: 3, leader: 2, member: 1 };
const MANAGERS = ["system_admin", "owner", "admin", "maintainer", "leader"];
function roleRank(role) {
  return RANK[role ?? ""] ?? 0;
}
function canManageMembers(actor) {
  return !!actor && MANAGERS.includes(actor);
}
function assignableRoleValues(actor) {
  if (!canManageMembers(actor)) return [];
  return ORG_ROLE_OPTIONS.map((o) => o.value).filter((role) => roleRank(role) <= roleRank(actor));
}
function canEditMember(actor, targetRole, isSelf) {
  return !isSelf && canManageMembers(actor) && roleRank(targetRole) <= roleRank(actor);
}
export {
  ORG_ROLE_OPTIONS,
  assignableRoleValues,
  canEditMember,
  canManageMembers,
  roleRank
};
