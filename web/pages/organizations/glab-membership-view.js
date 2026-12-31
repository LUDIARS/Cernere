function statusLabel(status) {
  if (status === "student") return "在校生";
  if (status === "alumni") return "OB";
  return "未記録";
}
function rowActions(member, selfUserId) {
  if (member.userId === selfUserId) return [];
  if (member.status === null) return [{ action: "join", label: "入会を記録" }];
  const base = member.status === "student" ? [{ action: "graduate", label: "OB にする" }] : [{ action: "restore_student", label: "在校生に戻す (訂正)" }];
  return [...base, { action: "sync", label: "GitHub に反映" }];
}
const SYNC_REASON = {
  github_not_configured: "GitHub 連携が未設定",
  github_unlinked: "GitHub 未連携",
  github_user_missing: "GitHub アカウントが見つからない"
};
function githubStateLabel(member) {
  if (!member.githubLinked) return "GitHub 未連携";
  if (member.githubSyncError) return `反映できていません: ${SYNC_REASON[member.githubSyncError] ?? member.githubSyncError}`;
  if (member.githubSyncedAt) return `反映済み (${new Date(member.githubSyncedAt).toLocaleString()})`;
  return member.status ? "未反映" : "";
}
const DISCREPANCY_LABEL = {
  alumni_in_student_team: "OB なのに在校生チームにいる",
  student_missing: "在校生なのに在校生チームにいない",
  alumni_missing: "OB なのに OB チームにいない",
  student_in_alumni_team: "在校生なのに OB チームにいる",
  unknown_member: "チームにいるが Cernere の記録に無い",
  unlinked: "記録はあるが GitHub 未連携"
};
function discrepancyLabel(kind) {
  return DISCREPANCY_LABEL[kind] ?? kind;
}
export {
  discrepancyLabel,
  githubStateLabel,
  rowActions,
  statusLabel
};
