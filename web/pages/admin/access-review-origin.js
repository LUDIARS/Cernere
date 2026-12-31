function registrationOriginLabel(item) {
  if (item.exception || item.registrationOrigin === "outside_venue") return "会場外からの登録 (例外)";
  if (item.registrationOrigin === "venue") return "会場で登録 (自動許可)";
  if (item.registrationOrigin === "discord_vob") {
    const joined = item.vob?.guildJoinedAt ? ` / サーバー参加 ${new Date(item.vob.guildJoinedAt).toLocaleString()}` : "";
    const kind = item.vob?.requiresApproval ? `サーバー参加 ${item.vob.approvalWindowDays ?? "数"} 日以内のため許可待ち` : "自動許可";
    return `V.O.B (Discord) から登録 (${kind})${item.vob ? ` / Discord ID ${item.vob.discordUserId}` : ""}${joined}`;
  }
  return null;
}
function orderedReviewActions(item, actions) {
  const preferred = item.defaultDecision;
  const hasPreferred = preferred !== null && actions.some((a) => a.decision === preferred);
  const ordered = hasPreferred ? [...actions.filter((a) => a.decision === preferred), ...actions.filter((a) => a.decision !== preferred)] : [...actions];
  return ordered.map((action) => ({
    action,
    primary: hasPreferred ? action.decision === preferred : action.decision === "approve" || action.decision === "unlock"
  }));
}
export {
  orderedReviewActions,
  registrationOriginLabel
};
