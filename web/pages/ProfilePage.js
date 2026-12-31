import { jsx, jsxs } from "/vendor/jsx.js";
import { useState, useEffect, useCallback } from "/vendor/react.js";
import { Link } from "/vendor/router.js";
import { useAuth } from "../contexts/AuthContext.js";
import { TestAccountDeletionSection } from "./TestAccountDeletionSection.js";
import { profile as profileApi, faceConsents } from "../lib/api.js";
function ProfilePage() {
  const { user } = useAuth();
  const [, setData] = useState(null);
  const [loading, setLoading] = useState(true);
  const [saving, setSaving] = useState(false);
  const [message, setMessage] = useState("");
  const [roleTitle, setRoleTitle] = useState("");
  const [bio, setBio] = useState("");
  const [expertiseText, setExpertiseText] = useState("");
  const [hobbiesText, setHobbiesText] = useState("");
  const [privacy, setPrivacy] = useState({
    bio: true,
    roleTitle: true,
    expertise: true,
    hobbies: true
  });
  useEffect(() => {
    profileApi.getMyProfile().then((p) => {
      setData(p);
      setRoleTitle(p.roleTitle);
      setBio(p.bio);
      setExpertiseText(p.expertise.join(", "));
      setHobbiesText(p.hobbies.join(", "));
      setPrivacy(p.privacy);
    }).catch(() => {
    }).finally(() => setLoading(false));
  }, []);
  const handleSave = useCallback(async () => {
    setSaving(true);
    setMessage("");
    try {
      const expertise = expertiseText.split(",").map((s) => s.trim()).filter(Boolean);
      const hobbies = hobbiesText.split(",").map((s) => s.trim()).filter(Boolean);
      const updated = await profileApi.updateMyProfile({
        roleTitle,
        bio,
        expertise,
        hobbies,
        privacy
      });
      setData(updated);
      setMessage("保存しました");
    } catch (e) {
      setMessage(e instanceof Error ? e.message : "保存に失敗しました");
    } finally {
      setSaving(false);
    }
  }, [roleTitle, bio, expertiseText, hobbiesText, privacy]);
  const togglePrivacy = (key) => {
    setPrivacy((prev) => ({ ...prev, [key]: !prev[key] }));
  };
  if (loading) {
    return jsx("div", { style: { display: "flex", alignItems: "center", justifyContent: "center", minHeight: "100vh" }, children: jsx("span", { style: { color: "var(--text-muted)" }, children: "Loading..." }) });
  }
  return jsx("div", { style: { minHeight: "100vh", background: "var(--bg)", padding: "2rem" }, children: jsxs("div", { style: { maxWidth: 640, margin: "0 auto" }, children: [
    jsx("div", { style: { display: "flex", alignItems: "center", justifyContent: "space-between", marginBottom: "1.5rem" }, children: jsx("h1", { style: { fontSize: "1.25rem", fontWeight: 600 }, children: "自分のデータ" }) }),
    jsxs(
      "div",
      {
        style: {
          background: "var(--bg-surface)",
          border: "1px solid var(--border)",
          borderRadius: "var(--radius)",
          padding: "1.5rem",
          marginBottom: "1rem"
        },
        children: [
          jsx("h2", { style: { fontSize: "1rem", fontWeight: 600, marginBottom: "0.5rem", color: "var(--text-muted)" }, children: "基本情報" }),
          jsxs("p", { children: [
            jsx("strong", { children: "名前:" }),
            " ",
            user?.name
          ] }),
          jsxs("p", { children: [
            jsx("strong", { children: "メール:" }),
            " ",
            user?.email
          ] }),
          jsxs("p", { children: [
            jsx("strong", { children: "システムロール:" }),
            " ",
            jsx("span", { className: "badge blue", children: user?.role })
          ] })
        ]
      }
    ),
    jsx(TestAccountDeletionSection, {}),
    jsxs(
      "div",
      {
        style: {
          background: "var(--bg-surface)",
          border: "1px solid var(--border)",
          borderRadius: "var(--radius)",
          padding: "1.5rem",
          marginBottom: "1rem"
        },
        children: [
          jsx("h2", { style: { fontSize: "1rem", fontWeight: 600, marginBottom: "1rem", color: "var(--text-muted)" }, children: "パーソナリティデータ" }),
          jsxs("div", { className: "form-group", children: [
            jsxs("div", { style: { display: "flex", alignItems: "center", justifyContent: "space-between" }, children: [
              jsx("label", { children: "役割" }),
              jsx(
                PrivacyToggle,
                {
                  enabled: privacy.roleTitle,
                  onToggle: () => togglePrivacy("roleTitle")
                }
              )
            ] }),
            jsx(
              "input",
              {
                value: roleTitle,
                onChange: (e) => setRoleTitle(e.target.value),
                placeholder: "例: フロントエンドエンジニア"
              }
            )
          ] }),
          jsxs("div", { className: "form-group", children: [
            jsxs("div", { style: { display: "flex", alignItems: "center", justifyContent: "space-between" }, children: [
              jsx("label", { children: "自己紹介" }),
              jsx(
                PrivacyToggle,
                {
                  enabled: privacy.bio,
                  onToggle: () => togglePrivacy("bio")
                }
              )
            ] }),
            jsx(
              "textarea",
              {
                value: bio,
                onChange: (e) => setBio(e.target.value),
                rows: 3,
                placeholder: "自己紹介を書いてください"
              }
            )
          ] }),
          jsxs("div", { className: "form-group", children: [
            jsxs("div", { style: { display: "flex", alignItems: "center", justifyContent: "space-between" }, children: [
              jsx("label", { children: "得意分野" }),
              jsx(
                PrivacyToggle,
                {
                  enabled: privacy.expertise,
                  onToggle: () => togglePrivacy("expertise")
                }
              )
            ] }),
            jsx(
              "input",
              {
                value: expertiseText,
                onChange: (e) => setExpertiseText(e.target.value),
                placeholder: "カンマ区切り: React, TypeScript, Rust"
              }
            )
          ] }),
          jsxs("div", { className: "form-group", children: [
            jsxs("div", { style: { display: "flex", alignItems: "center", justifyContent: "space-between" }, children: [
              jsx("label", { children: "趣味" }),
              jsx(
                PrivacyToggle,
                {
                  enabled: privacy.hobbies,
                  onToggle: () => togglePrivacy("hobbies")
                }
              )
            ] }),
            jsx(
              "input",
              {
                value: hobbiesText,
                onChange: (e) => setHobbiesText(e.target.value),
                placeholder: "カンマ区切り: 読書, キャンプ, ゲーム"
              }
            )
          ] }),
          jsxs("div", { style: { display: "flex", alignItems: "center", gap: "1rem", marginTop: "1rem" }, children: [
            jsx("button", { className: "primary", onClick: handleSave, disabled: saving, children: saving ? "保存中..." : "保存" }),
            message && jsx("span", { style: { fontSize: "0.85rem", color: message.includes("失敗") ? "var(--red)" : "var(--green)" }, children: message })
          ] })
        ]
      }
    ),
    jsxs(
      "div",
      {
        style: {
          background: "var(--bg-surface)",
          border: "1px solid var(--border)",
          borderRadius: "var(--radius)",
          padding: "1.5rem",
          marginBottom: "1rem"
        },
        children: [
          jsx("h2", { style: { fontSize: "1rem", fontWeight: 600, marginBottom: "0.5rem", color: "var(--text-muted)" }, children: "プライバシーについて" }),
          jsx("p", { style: { fontSize: "0.85rem", color: "var(--text-muted)", lineHeight: 1.7 }, children: "各フィールド右側のトグルで公開 / 非公開を切り替えられます。 非公開にしたフィールドは、他のユーザーやツールからのプロファイル参照時に表示されません。 データ自体はサーバーに保存されますが、API レスポンスからフィルタされます。" })
        ]
      }
    ),
    jsxs(
      "div",
      {
        style: {
          background: "var(--bg-surface)",
          border: "1px solid var(--border)",
          borderRadius: "var(--radius)",
          padding: "1.5rem"
        },
        children: [
          jsx("h2", { style: { fontSize: "1rem", fontWeight: 600, marginBottom: "0.5rem", color: "var(--text-muted)" }, children: "データ管理" }),
          jsx("p", { style: { fontSize: "0.85rem", color: "var(--text-muted)", lineHeight: 1.7, marginBottom: "0.75rem" }, children: "データのオプトアウト（削除）を管理できます。 オプトアウトすると該当カテゴリのデータは完全に削除されます。" }),
          jsx(Link, { to: "/data-optout", children: jsx(
            "button",
            {
              style: {
                fontSize: "0.85rem",
                padding: "0.4rem 1rem",
                borderRadius: "var(--radius)",
                border: "1px solid var(--border)",
                background: "var(--bg-surface)",
                color: "var(--text)",
                cursor: "pointer"
              },
              children: "データオプトアウト管理"
            }
          ) })
        ]
      }
    ),
    jsxs("p", { style: { fontSize: "0.85rem", color: "var(--text-muted)", marginTop: "1rem" }, children: [
      "パスキー・別の端末の追加・連携アカウントは ",
      jsx(Link, { to: "/devices", children: "端末とログイン" }),
      " にあります。"
    ] }),
    jsx(FaceConsentSection, {})
  ] }) });
}
function FaceConsentSection() {
  const [items, setItems] = useState([]);
  const [message, setMessage] = useState("");
  const refresh = useCallback(async () => {
    try {
      setItems((await faceConsents.status()).items);
    } catch (error) {
      setMessage(`⚠ ${error.message}`);
    }
  }, []);
  useEffect(() => {
    void refresh();
  }, [refresh]);
  const revoke = async (facilityId) => {
    if (!window.confirm("この施設の顔認証の同意を撤回しますか？ 施設の受付端末にある顔データは同期時に削除されます。この操作は取り消せません。")) return;
    try {
      await faceConsents.revoke(facilityId);
      setMessage("✓ 顔認証の同意を撤回しました");
      await refresh();
    } catch (error) {
      setMessage(`⚠ ${error.message}`);
    }
  };
  return jsxs("div", { style: { background: "var(--bg-surface-2)", border: "1px solid var(--border)", borderRadius: "var(--radius)", padding: "1.5rem", marginTop: "1rem" }, children: [
    jsx("h2", { style: { fontSize: "1rem", fontWeight: 600, marginBottom: "0.5rem", color: "var(--text-muted)" }, children: "顔認証" }),
    jsx("p", { style: { fontSize: "0.85rem", color: "var(--text-muted)" }, children: "顔の特徴テンプレートと顔写真は施設の受付端末 (kiosk) にのみ暗号化して保存され、施設外へは出ません。ここには同意の記録だけがあります。撤回すると、施設の端末にある顔データは同期時に削除されます。" }),
    message && jsx("p", { style: { fontSize: "0.8rem", color: message.startsWith("⚠") ? "var(--red)" : "var(--green)" }, children: message }),
    items.length === 0 ? jsx("p", { style: { fontSize: "0.85rem", color: "var(--text-muted)" }, children: "顔認証の同意はありません。" }) : jsx("ul", { style: { listStyle: "none", padding: 0, margin: 0 }, children: items.map((item) => jsxs("li", { style: { display: "flex", gap: "0.75rem", alignItems: "center", padding: "0.5rem 0" }, children: [
      jsxs("span", { style: { flex: 1, fontSize: "0.85rem" }, children: [
        item.reconsentRequired ? "再同意が必要 (同意文が更新されました)" : "同意済み",
        " (",
        new Date(item.at).toLocaleDateString(),
        ")"
      ] }),
      jsx("button", { type: "button", onClick: () => {
        void revoke(item.facilityId);
      }, style: { color: "var(--red)", border: "1px solid var(--red)", background: "transparent", borderRadius: "var(--radius-sm)", padding: "0.25rem 0.6rem" }, children: "撤回" })
    ] }, item.facilityId)) })
  ] });
}
function PrivacyToggle({ enabled, onToggle }) {
  return jsx(
    "button",
    {
      type: "button",
      onClick: onToggle,
      style: {
        fontSize: "0.7rem",
        padding: "0.15rem 0.5rem",
        borderRadius: "10px",
        border: `1px solid ${enabled ? "var(--green)" : "var(--text-muted)"}`,
        background: enabled ? "rgba(63, 185, 80, 0.1)" : "transparent",
        color: enabled ? "var(--green)" : "var(--text-muted)",
        cursor: "pointer",
        fontWeight: 600
      },
      children: enabled ? "公開" : "非公開"
    }
  );
}
export {
  ProfilePage
};
