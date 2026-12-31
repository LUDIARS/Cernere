import { jsx, jsxs } from "/vendor/jsx.js";
import { audienceLabel } from "../consent/consent-labels.js";
import { isSignupFieldVisible } from "../../lib/signup-fields-api.js";
import { SignupFieldTabs } from "./SignupFieldTabs.js";
const fieldStyle = { padding: "0.55rem 0", borderTop: "1px solid var(--border)", fontSize: "0.85rem" };
const inputStyle = {
  width: "100%",
  padding: "0.45rem 0.6rem",
  marginTop: "0.3rem",
  boxSizing: "border-box",
  background: "var(--bg)",
  color: "var(--text)",
  border: "1px solid var(--border)",
  borderRadius: "var(--radius-sm)"
};
const noteStyle = { color: "var(--text-muted)", fontSize: "0.75rem", marginTop: "0.2rem" };
function visibilityText(visibleTo, sharedWith) {
  if (sharedWith) {
    return sharedWith.length === 0 ? "このサービス" : `このサービス / ${audienceLabel({ audience: "other_services", source: "cernere", services: sharedWith })}`;
  }
  if (!visibleTo || visibleTo.length === 0) return "このサービス";
  return visibleTo.map((audience) => audienceLabel({ audience, source: "service" })).join(" / ");
}
function FieldInput(props) {
  const { field, value, invalid, disabled, onChange } = props;
  const id = `signup-field-${field.column}`;
  const style = invalid ? { ...inputStyle, borderColor: "var(--red)" } : inputStyle;
  const common = { id, disabled, "aria-invalid": invalid, "aria-required": field.required };
  switch (field.input) {
    case "tabs":
      return jsx(SignupFieldTabs, { field, value, disabled, onChange });
    case "textarea":
      return jsx(
        "textarea",
        {
          ...common,
          rows: 3,
          maxLength: field.maxLength ?? void 0,
          placeholder: field.placeholder ?? void 0,
          value: typeof value === "string" ? value : "",
          onChange: (e) => onChange(e.target.value),
          style
        }
      );
    case "select":
      return jsxs("select", { ...common, value: typeof value === "string" ? value : "", onChange: (e) => onChange(e.target.value || null), style, children: [
        jsx("option", { value: "", children: "選んでください" }),
        (field.options ?? []).map((o) => jsx("option", { value: o.value, children: o.label }, o.value))
      ] });
    case "boolean":
      return jsxs(
        "select",
        {
          ...common,
          value: value === true ? "true" : value === false ? "false" : "",
          onChange: (e) => onChange(e.target.value === "" ? null : e.target.value === "true"),
          style,
          children: [
            jsx("option", { value: "", children: "選んでください" }),
            jsx("option", { value: "true", children: "はい" }),
            jsx("option", { value: "false", children: "いいえ" })
          ]
        }
      );
    case "number":
      return jsx(
        "input",
        {
          ...common,
          type: "number",
          inputMode: "numeric",
          step: 1,
          min: field.minimum,
          placeholder: field.placeholder ?? void 0,
          value: typeof value === "number" || typeof value === "string" ? String(value) : "",
          onChange: (e) => onChange(e.target.value === "" ? null : e.target.value),
          style
        }
      );
    default:
      return jsx(
        "input",
        {
          ...common,
          type: "text",
          maxLength: field.maxLength ?? void 0,
          placeholder: field.placeholder ?? void 0,
          value: typeof value === "string" ? value : "",
          onChange: (e) => onChange(e.target.value),
          style
        }
      );
  }
}
function SignupFieldsForm(props) {
  const { serviceName, fields, values, errors, disabled, onChange } = props;
  if (fields.length === 0) return null;
  return jsxs("div", { style: { marginBottom: "1rem" }, children: [
    jsxs("p", { style: { fontSize: "0.85rem", fontWeight: 600, margin: "0 0 0.25rem" }, children: [
      serviceName,
      " で使う情報"
    ] }),
    fields.filter((field) => isSignupFieldVisible(field, values)).map((field) => {
      const error = errors?.[field.column];
      return jsxs("div", { style: fieldStyle, children: [
        jsxs("label", { id: `signup-field-${field.column}-label`, htmlFor: `signup-field-${field.column}`, style: { fontWeight: 600 }, children: [
          field.label,
          !field.required && "（任意）",
          field.required && jsx("span", { style: { color: "var(--red)", marginLeft: "0.3rem" }, "aria-label": "必須", children: "*" })
        ] }),
        jsx(
          FieldInput,
          {
            field,
            value: values[field.column] ?? null,
            invalid: !!error,
            disabled,
            onChange: (value) => onChange(field.column, value)
          }
        ),
        error && jsx("div", { role: "alert", style: { color: "var(--red)", fontSize: "0.78rem", marginTop: "0.2rem" }, children: error }),
        field.help && jsx("div", { style: noteStyle, children: field.help }),
        jsxs("div", { style: noteStyle, children: [
          "誰が読めるか: ",
          visibilityText(field.visibleTo, field.sharedWith)
        ] })
      ] }, field.column);
    }),
    jsxs("p", { style: noteStyle, children: [
      jsx("span", { style: { color: "var(--red)" }, children: "*" }),
      " は必須です。"
    ] })
  ] });
}
export {
  SignupFieldsForm
};
