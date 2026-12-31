import { jsx, jsxs } from "/vendor/jsx.js";
import { messageStyle } from "../security/panel-styles.js";
function ServiceUsageWarning({ services, subject }) {
  if (services.length === 0) {
    return jsxs("div", { style: messageStyle(false), children: [
      subject,
      "で使っていたサービスはありません。"
    ] });
  }
  return jsxs("div", { role: "note", style: messageStyle(true), children: [
    subject,
    "で使っていたサービス: ",
    jsx("strong", { children: services.map((s) => s.name).join("、") }),
    "。 連携後は連携の番号で扱われ、",
    subject,
    "で保存されていたデータは見えなくなります (データは移りません)。"
  ] });
}
export {
  ServiceUsageWarning
};
