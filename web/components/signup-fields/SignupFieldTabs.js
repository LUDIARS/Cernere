import { jsx } from "/vendor/jsx.js";
function SignupFieldTabs({ field, value, disabled, onChange }) {
  const options = field.options ?? [];
  return jsx(
    "div",
    {
      id: `signup-field-${field.column}`,
      role: "radiogroup",
      "aria-labelledby": `signup-field-${field.column}-label`,
      style: { display: "flex", gap: "0.5rem", marginTop: "0.5rem" },
      children: options.map((option, index) => jsx(
        "button",
        {
          type: "button",
          role: "radio",
          disabled,
          "aria-checked": value === option.value,
          tabIndex: value === option.value || !options.some((item) => item.value === value) && index === 0 ? 0 : -1,
          onClick: () => onChange(option.value),
          onKeyDown: (event) => {
            const next = event.key === "ArrowRight" || event.key === "ArrowDown" ? (index + 1) % options.length : event.key === "ArrowLeft" || event.key === "ArrowUp" ? (index + options.length - 1) % options.length : event.key === "Home" ? 0 : event.key === "End" ? options.length - 1 : null;
            if (next === null) return;
            event.preventDefault();
            onChange(options[next].value);
            event.currentTarget.parentElement?.children[next]?.focus();
          },
          style: {
            flex: 1,
            padding: "0.65rem",
            cursor: "pointer",
            borderRadius: "var(--radius-sm)",
            border: value === option.value ? "2px solid currentColor" : "1px solid var(--border)",
            background: "var(--bg)",
            color: "var(--text)",
            fontWeight: value === option.value ? 700 : 400
          },
          children: option.label
        },
        option.value
      ))
    }
  );
}
export {
  SignupFieldTabs
};
