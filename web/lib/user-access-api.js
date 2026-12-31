import { wsClient } from "./ws-client.js";
const userAccess = {
  status() {
    return wsClient.sendCommand("user_access", "status", {});
  },
  apply(purpose) {
    return wsClient.sendCommand("user_access", "apply", { purpose });
  },
  withdraw() {
    return wsClient.sendCommand("user_access", "withdraw", {});
  },
  async list(status) {
    return (await wsClient.sendCommand("user_access", "list", { status })).items;
  },
  decide(item, decision, reasonCode) {
    return wsClient.sendCommand("user_access", "decide", {
      userId: item.userId,
      decision,
      expectedRevision: item.revision,
      reasonCode
    });
  }
};
function isApprovalRequired(err) {
  return err instanceof Error && /waiting for approval|approval_required/i.test(err.message);
}
export {
  isApprovalRequired,
  userAccess
};
