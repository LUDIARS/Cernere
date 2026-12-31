import { Fragment, jsx, jsxs } from "/vendor/jsx.js";
import { useEffect, useState } from "/vendor/react.js";
import { useSearchParams } from "/vendor/router.js";
import { useAuth } from "../../contexts/AuthContext.js";
import { LoginPage } from "../LoginPage.js";
import { PermissionList, initialRecommendedSelection } from "../../components/consent/PermissionList.js";
import { SignupFieldsForm } from "../../components/signup-fields/SignupFieldsForm.js";
import {
  ConsentApiError,
  consentTicketApi,
  deliverConsentOutcome
} from "../../lib/consent-api.js";
import {
  initialSignupValues,
  requiredFilled
} from "../../lib/signup-fields-api.js";
const shellStyle = {
  minHeight: "100vh",
  display: "flex",
  alignItems: "center",
  justifyContent: "center",
  background: "var(--bg)"
};
const cardStyle = {
  width: 520,
  maxWidth: "calc(100vw - 2rem)",
  background: "var(--bg-surface)",
  border: "1px solid var(--border)",
  borderRadius: "var(--radius)",
  padding: "2rem"
};
function ConsentPage() {
  const { user, loading } = useAuth();
  const [params] = useSearchParams();
  const ticket = params.get("ticket") ?? "";
  const [phase, setPhase] = useState("loading");
  const [info, setInfo] = useState(null);
  const [selected, setSelected] = useState(new Set());
  const [values, setValues] = useState({});
  const [fieldErrors, setFieldErrors] = useState({});
  const [message, setMessage] = useState("");
  const [busy, setBusy] = useState(false);
  useEffect(() => {
    if (loading) return;
    if (!ticket) {
      setMessage("確認するリクエストが指定されていません。サービスからもう一度ログインしてください。");
      setPhase("error");
      return;
    }
    let cancelled = false;
    setPhase("loading");
    consentTicketApi.get(ticket).then((result) => {
      if (cancelled) return;
      setInfo(result);
      setSelected(initialRecommendedSelection(result.view));
      setValues(initialSignupValues(result.signupFields?.fields ?? []));
      setPhase("ready");
    }).catch((e) => {
      if (cancelled) return;
      if (e instanceof ConsentApiError && e.code === "consent_session_required" && !user) {
        setPhase("needs_login");
        return;
      }
      setMessage(e instanceof Error ? e.message : "読み込みに失敗しました");
      setPhase("error");
    });
    return () => {
      cancelled = true;
    };
  }, [ticket, user, loading]);
  const decide = async (decision) => {
    setBusy(true);
    setMessage("");
    setFieldErrors({});
    try {
      const fields = decision === "grant" && info?.signupFields ? values : void 0;
      const outcome = await consentTicketApi.decide(ticket, decision, [...selected], fields);
      if (deliverConsentOutcome(outcome)) return;
      setMessage(decision === "grant" ? "許可しました。サービスの画面に戻り、もう一度ログインしてください。" : "許可しなかったため、このサービスにはログインしませんでした。");
      setPhase("done");
    } catch (e) {
      if (e instanceof ConsentApiError && e.fieldErrors) {
        setFieldErrors(e.fieldErrors);
        setMessage("入力内容を確認してください。");
        return;
      }
      setMessage(e instanceof Error ? e.message : "処理に失敗しました");
    } finally {
      setBusy(false);
    }
  };
  const fieldsReady = requiredFilled(info?.signupFields?.fields ?? [], values);
  if (loading || phase === "loading") {
    return jsx("div", { style: shellStyle, children: jsx("span", { style: { color: "var(--text-muted)" }, children: "Loading..." }) });
  }
  if (phase === "needs_login") return jsx(LoginPage, {});
  return jsx("div", { style: shellStyle, children: jsxs("div", { style: cardStyle, children: [
    jsx("h1", { style: { fontSize: "1.3rem", fontWeight: 700, marginBottom: "0.25rem", textAlign: "center" }, children: "サービスの権限の確認" }),
    info && jsxs("p", { style: { color: "var(--text-muted)", fontSize: "0.85rem", textAlign: "center", marginBottom: "1.25rem" }, children: [
      jsx("strong", { style: { color: "var(--text)" }, children: info.serviceName }),
      " を使うために、次の権限を確認してください。",
      info.signupFields && info.signupFields.fields.length > 0 && "あわせて、このサービスで使う情報を入力してください。",
      info.view.reconsent && jsxs(Fragment, { children: [
        jsx("br", {}),
        "前回の確認から権限が増えています。"
      ] })
    ] }),
    message && jsx("div", { role: "status", style: { border: "1px solid var(--border)", borderRadius: "var(--radius-sm)", padding: "0.6rem 0.75rem", marginBottom: "1rem", fontSize: "0.85rem" }, children: message }),
    info && phase === "ready" && jsxs(Fragment, { children: [
      jsx(
        PermissionList,
        {
          view: info.view,
          selected,
          disabled: busy,
          onToggle: (key, checked) => setSelected((prev) => {
            const next = new Set(prev);
            if (checked) next.add(key);
            else next.delete(key);
            return next;
          })
        }
      ),
      info.signupFields && jsx(
        SignupFieldsForm,
        {
          serviceName: info.serviceName,
          fields: info.signupFields.fields,
          values,
          errors: fieldErrors,
          disabled: busy,
          onChange: (column, value) => setValues((prev) => ({ ...prev, [column]: value }))
        }
      ),
      jsx("p", { style: { fontSize: "0.75rem", color: "var(--text-muted)", marginBottom: "1rem" }, children: "あとから Cernere の「サービスの権限」で推奨の取り消しや、このサービスの利用停止ができます。" }),
      jsxs("div", { style: { display: "flex", gap: "0.75rem" }, children: [
        jsx(
          "button",
          {
            type: "button",
            disabled: busy,
            onClick: () => void decide("deny"),
            style: { flex: 1, padding: "0.6rem", background: "var(--bg-surface-2)", border: "1px solid var(--border)", borderRadius: "var(--radius-sm)", color: "var(--text)" },
            children: "許可しない"
          }
        ),
        jsx("button", { type: "button", className: "primary", disabled: busy || !fieldsReady, onClick: () => void decide("grant"), style: { flex: 1, padding: "0.6rem" }, children: busy ? "処理中..." : "許可して続ける" })
      ] })
    ] })
  ] }) });
}
export {
  ConsentPage
};
