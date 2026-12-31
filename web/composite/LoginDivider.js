import { jsx, jsxs } from "/vendor/jsx.js";
function LoginDivider({ label }) {
  return jsxs(
    "div",
    {
      style: {
        display: "flex",
        alignItems: "center",
        gap: "0.75rem",
        margin: "1.25rem 0",
        color: "var(--text-muted, #888)",
        fontSize: "0.8rem"
      },
      children: [
        jsx("div", { style: { flex: 1, height: 1, background: "var(--border, #ccc)" } }),
        jsx("span", { children: label }),
        jsx("div", { style: { flex: 1, height: 1, background: "var(--border, #ccc)" } })
      ]
    }
  );
}
export {
  LoginDivider
};
