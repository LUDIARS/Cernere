import { jsx, jsxs } from "/vendor/jsx.js";
import { Navigate } from "/vendor/router.js";
import { useAuth } from "../../contexts/AuthContext.js";
import { useWorkloadCommand } from "./workload/useWorkloadCommand.js";
import { RegistrationForm } from "./workload/RegistrationForm.js";
import { MonitorGrantForm } from "./workload/MonitorGrantForm.js";
import { ServiceGrantForm } from "./workload/ServiceGrantForm.js";
import { RevocationForm } from "./workload/RevocationForm.js";
import { CommandReceipt } from "./workload/CommandReceipt.js";
function WorkloadAuthorityPage() {
  const { user } = useAuth();
  if (!user || user.role !== "admin") return jsx(Navigate, { to: "/", replace: true });
  return jsx(WorkloadAdministration, {}, user.id);
}
function WorkloadAdministration() {
  const { wsConnected } = useAuth();
  const command = useWorkloadCommand();
  const disabled = !wsConnected || command.busy || command.uncertain || command.receipt !== null;
  return jsxs("main", { className: "workload-admin", children: [
    jsx("h2", { children: "拠点認証" }),
    jsx("p", { children: "拠点の登録、監視・サービス操作・取得の許可、不要になった登録の失効を行います。通信の設定と疎通確認は各拠点で別途必要です。" }),
    !wsConnected && jsx("p", { role: "status", children: "接続待ちです。接続が戻るまで操作できません。" }),
    command.busy && jsx("p", { role: "status", children: "結果を待っています。再送やページ移動をしないでください。" }),
    command.message && jsx("p", { role: command.uncertain ? "alert" : "status", children: command.message }),
    command.receipt && jsx(CommandReceipt, { receipt: command.receipt, dismiss: command.dismiss }),
    jsx(RegistrationForm, { disabled, send: command.send }),
    jsx(MonitorGrantForm, { disabled, send: command.send }),
    jsx(ServiceGrantForm, { disabled, send: command.send }),
    jsx(RevocationForm, { disabled, send: command.send })
  ] });
}
export {
  WorkloadAuthorityPage
};
