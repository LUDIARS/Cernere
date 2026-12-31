import { jsx, jsxs } from "/vendor/jsx.js";
import { useState } from "/vendor/react.js";
function IdentityForm({ connection, configuration, busy, save }) {
  const [userId, setUserId] = useState("");
  const [subject, setSubject] = useState("");
  const members = configuration.members.filter((member) => member.organizationId === connection.organizationId);
  const identities = configuration.identities.filter((identity) => identity.projectKey === connection.projectKey);
  return jsxs("section", { style: { marginTop: "1.5rem" }, children: [
    jsx("h3", { children: "ユーザー対応" }),
    jsx("p", { children: "Cloudflare のユーザー ID（subject）を組織メンバーに対応付けます。メールアドレスによる自動登録は行いません。" }),
    jsx("form", { onSubmit: (event) => {
      event.preventDefault();
      void save("save_identity", { projectKey: connection.projectKey, userId, cloudflareSubject: subject.trim(), isActive: true });
      setSubject("");
    }, children: jsxs("fieldset", { disabled: busy, style: { display: "grid", gap: "0.75rem", border: "1px solid var(--border)" }, children: [
      jsx("legend", { children: "対応付け・再有効化" }),
      jsxs("label", { children: [
        "組織メンバー ",
        jsxs("select", { required: true, value: userId, onChange: (e) => setUserId(e.target.value), children: [
          jsx("option", { value: "", children: "選択してください" }),
          members.map((member) => jsxs("option", { value: member.userId, children: [
            member.name,
            " (",
            member.role,
            ")"
          ] }, member.userId))
        ] })
      ] }),
      jsxs("label", { children: [
        "Cloudflare subject（UUID） ",
        jsx("input", { required: true, autoComplete: "off", value: subject, onChange: (e) => setSubject(e.target.value) })
      ] }),
      jsx("button", { type: "submit", className: "primary", children: "ユーザー対応を保存" })
    ] }) }),
    jsx("ul", { children: identities.map((identity) => jsxs("li", { style: { margin: "0.7rem 0", overflowWrap: "anywhere" }, children: [
      members.find((member) => member.userId === identity.userId)?.name ?? identity.userId,
      " — ",
      identity.isActive ? "有効" : "失効済み",
      " ",
      jsx("button", { disabled: busy || !identity.isActive, onClick: () => void save("revoke_user", { projectKey: connection.projectKey, userId: identity.userId }), children: "アクセスを失効" })
    ] }, identity.userId)) })
  ] });
}
export {
  IdentityForm
};
