import { jsx, jsxs } from "/vendor/jsx.js";
import { useState } from "/vendor/react.js";
import { bodyTextStyle, messageStyle, panelStyle, panelTitleStyle, primaryButton } from "../../components/security/panel-styles.js";
import { SignupFieldsForm } from "../../components/signup-fields/SignupFieldsForm.js";
import {
  initialSignupValues,
  requiredFilled,
  signupFieldsApi
} from "../../lib/signup-fields-api.js";
function ServiceFieldsStep({ service, onDone }) {
  const [values, setValues] = useState(() => initialSignupValues(service.fields));
  const [errors, setErrors] = useState({});
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState("");
  const ready = requiredFilled(service.fields, values);
  const save = async () => {
    setBusy(true);
    setError("");
    setErrors({});
    try {
      const result = await signupFieldsApi.save(service.projectKey, values);
      if (!result.ok) {
        setErrors(result.fieldErrors);
        setError("入力内容を確認してください。");
        return;
      }
      onDone();
    } catch (e) {
      setError(e.message);
    } finally {
      setBusy(false);
    }
  };
  return jsxs("div", { style: panelStyle, children: [
    jsxs("h2", { style: panelTitleStyle, children: [
      "📝 ",
      service.serviceName,
      " で使う情報"
    ] }),
    jsxs("p", { style: bodyTextStyle, children: [
      service.serviceName,
      " を使うために必要な情報です。あとから Cernere の「サービスの権限」で直せます。"
    ] }),
    error && jsx("div", { role: "alert", style: messageStyle(true), children: error }),
    jsx(
      SignupFieldsForm,
      {
        serviceName: service.serviceName,
        fields: service.fields,
        values,
        errors,
        disabled: busy,
        onChange: (column, value) => setValues((prev) => ({ ...prev, [column]: value }))
      }
    ),
    jsx("button", { type: "button", onClick: () => {
      void save();
    }, disabled: busy || !ready, style: primaryButton(busy || !ready), children: "保存して次へ" })
  ] });
}
export {
  ServiceFieldsStep
};
