import { Fragment, jsx, jsxs } from "/vendor/jsx.js";
import { useEffect, useRef, useState } from "/vendor/react.js";
import { useSearchParams } from "/vendor/router.js";
import { useAuth } from "../../contexts/AuthContext.js";
import { LoginPage } from "../LoginPage.js";
import { oidc } from "../../lib/api.js";
import { PermissionList, initialRecommendedSelection } from "../../components/consent/PermissionList.js";
const SCOPE_LABELS = {
  openid: "基本的な ID (あなたを識別するための固有 ID)",
  email: "メールアドレス",
  profile: "プロフィール (表示名・ユーザー名・アイコン)"
};
function Spinner() {
  return jsx("div", { style: { display: "flex", alignItems: "center", justifyContent: "center", minHeight: "100vh" }, children: jsx("span", { style: { color: "var(--text-muted)" }, children: "Loading..." }) });
}
function OidcConsentPage() {
  const { user, loading, logout } = useAuth();
  const [params] = useSearchParams();
  const requestId = params.get("request_id") ?? "";
  const [info, setInfo] = useState(null);
  const [loadingInfo, setLoadingInfo] = useState(true);
  const [error, setError] = useState("");
  const [busy, setBusy] = useState(false);
  const [selected, setSelected] = useState(new Set());
  const autoApproved = useRef(false);
  useEffect(() => {
    if (!requestId) {
      setError("認可リクエストが指定されていません (request_id 無し)");
      setLoadingInfo(false);
      return;
    }
    let cancelled = false;
    setLoadingInfo(true);
    setInfo(null);
    setSelected(new Set());
    setError("");
    oidc.getRequest(requestId).then((result) => {
      if (cancelled) return;
      setInfo(result);
      if (result.consent) setSelected(initialRecommendedSelection(result.consent.view));
    }).catch((e) => {
      if (!cancelled) setError(e instanceof Error ? e.message : "リクエストの読み込みに失敗しました");
    }).finally(() => {
      if (!cancelled) setLoadingInfo(false);
    });
    return () => {
      cancelled = true;
    };
  }, [requestId, user]);
  useEffect(() => {
    if (!user || !info?.consent?.satisfied || info.reauthenticationRequired || autoApproved.current) return;
    autoApproved.current = true;
    setBusy(true);
    oidc.approve(requestId).then(({ redirectTo }) => {
      window.location.href = redirectTo;
    }).catch((e) => {
      setError(e instanceof Error ? e.message : "処理に失敗しました");
      setBusy(false);
    });
  }, [user, info, requestId]);
  if (loading) return jsx(Spinner, {});
  if (!user) return jsx(LoginPage, {});
  if (loadingInfo) return jsx(Spinner, {});
  const act = async (kind) => {
    setBusy(true);
    setError("");
    try {
      const recommended = info?.consent ? [...selected] : void 0;
      const { redirectTo } = kind === "approve" ? await oidc.approve(requestId, recommended, info?.mcp ? [...selected] : void 0) : await oidc.deny(requestId);
      window.location.href = redirectTo;
    } catch (e) {
      setError(e instanceof Error ? e.message : "処理に失敗しました");
      setBusy(false);
    }
  };
  const reauthenticate = async () => {
    setBusy(true);
    try {
      await logout();
    } catch (e) {
      setError(e instanceof Error ? e.message : "ログアウトに失敗しました");
    } finally {
      setBusy(false);
    }
  };
  let redirectHost = info?.redirectUri ?? "";
  try {
    redirectHost = new URL(info.redirectUri).host;
  } catch {
  }
  return jsx("div", { style: { minHeight: "100vh", display: "flex", alignItems: "center", justifyContent: "center", background: "var(--bg)" }, children: jsxs("div", { style: { width: 440, background: "var(--bg-surface)", border: "1px solid var(--border)", borderRadius: "var(--radius)", padding: "2rem" }, children: [
    jsxs("div", { style: { textAlign: "center", marginBottom: "1.25rem" }, children: [
      jsx("h1", { style: { fontSize: "1.3rem", fontWeight: 700, marginBottom: "0.25rem" }, children: "アクセスの許可" }),
      jsxs("p", { style: { color: "var(--text-muted)", fontSize: "0.85rem" }, children: [
        jsx("strong", { style: { color: "var(--text)" }, children: info?.clientName ?? "アプリ" }),
        " が あなたの Cernere アカウントへのアクセスを求めています"
      ] })
    ] }),
    error && jsxs("div", { style: { background: "rgba(248, 81, 73, 0.1)", border: "1px solid var(--red)", borderRadius: "var(--radius-sm)", padding: "0.5rem 0.75rem", marginBottom: "1rem", fontSize: "0.85rem", color: "var(--red)" }, children: [
      error,
      jsx("div", { children: jsx("button", { disabled: busy, onClick: () => void reauthenticate(), children: "再度ログインする" }) })
    ] }),
    info && jsxs(Fragment, { children: [
      info.reauthenticationRequired && jsxs("div", { role: "status", style: { marginBottom: "1rem" }, children: [
        jsx("p", { children: info.authenticationMessage ?? "再認証が必要です。" }),
        jsx("button", { onClick: () => void reauthenticate(), disabled: busy, children: "再度ログインする" }),
        " ",
        jsx("a", { href: "/profile", target: "_blank", rel: "noreferrer", children: "パスキー・MFA を設定" }),
        jsx("p", { children: "設定後はこの画面へ戻り、再度ログインしてください。" })
      ] }),
      jsxs("div", { style: { background: "var(--bg-surface-2)", border: "1px solid var(--border)", borderRadius: "var(--radius-sm)", padding: "0.75rem 1rem", marginBottom: "1rem", fontSize: "0.8rem", color: "var(--text-muted)" }, children: [
        "ログイン中: ",
        jsx("strong", { style: { color: "var(--text)" }, children: user.name }),
        "（",
        user.email,
        "）"
      ] }),
      info.mcp ? jsxs("fieldset", { disabled: busy || info.reauthenticationRequired, style: { margin: "1rem 0" }, children: [
        jsx("legend", { children: "サービスの操作権限" }),
        jsx("p", { children: jsx("strong", { children: info.mcp.projectKey }) }),
        jsx("p", { style: { overflowWrap: "anywhere" }, children: info.mcp.resource }),
        info.mcp.permissions.map((permission) => jsxs("label", { style: { display: "block", padding: "0.25rem 0" }, children: [
          jsx(
            "input",
            {
              type: "checkbox",
              checked: selected.has(permission),
              onChange: (event) => {
                const checked = event.target.checked;
                setSelected((previous) => {
                  const next = new Set(previous);
                  if (checked) next.add(permission);
                  else next.delete(permission);
                  return next;
                });
              }
            }
          ),
          " ",
          permission
        ] }, permission))
      ] }) : info.consent ? jsx(
        PermissionList,
        {
          view: info.consent.view,
          selected,
          disabled: busy,
          onToggle: (key, checked) => setSelected((prev) => {
            const next = new Set(prev);
            if (checked) next.add(key);
            else next.delete(key);
            return next;
          })
        }
      ) : jsxs(Fragment, { children: [
        jsx("p", { style: { fontSize: "0.85rem", fontWeight: 600, marginBottom: "0.5rem" }, children: "共有される情報" }),
        jsx("ul", { style: { listStyle: "none", padding: 0, margin: "0 0 1.25rem" }, children: info.scopes.map((s) => jsxs("li", { style: { display: "flex", gap: "0.5rem", alignItems: "flex-start", padding: "0.4rem 0", fontSize: "0.85rem" }, children: [
          jsx("span", { style: { color: "var(--accent)" }, children: "✓" }),
          jsx("span", { children: SCOPE_LABELS[s] ?? s })
        ] }, s)) })
      ] }),
      jsxs("p", { style: { fontSize: "0.75rem", color: "var(--text-muted)", marginBottom: "1.25rem" }, children: [
        "承認すると ",
        jsx("strong", { style: { color: "var(--text)" }, children: redirectHost }),
        " にリダイレクトされます。"
      ] }),
      jsxs("div", { style: { display: "flex", gap: "0.75rem" }, children: [
        jsx(
          "button",
          {
            type: "button",
            onClick: () => act("deny"),
            disabled: busy,
            style: { flex: 1, padding: "0.6rem", background: "var(--bg-surface-2)", border: "1px solid var(--border)", borderRadius: "var(--radius-sm)", color: "var(--text)", cursor: busy ? "not-allowed" : "pointer", opacity: busy ? 0.6 : 1 },
            children: "拒否"
          }
        ),
        jsx(
          "button",
          {
            type: "button",
            className: "primary",
            onClick: () => act("approve"),
            disabled: busy || info.reauthenticationRequired || !!info.mcp && selected.size === 0,
            style: { flex: 1, padding: "0.6rem" },
            children: busy ? "処理中..." : "許可する"
          }
        )
      ] })
    ] })
  ] }) });
}
export {
  OidcConsentPage
};
