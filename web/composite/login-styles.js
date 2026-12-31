const labelStyle = {
  display: "block",
  fontSize: "0.8rem",
  color: "var(--text-muted, #888)",
  marginBottom: "0.25rem"
};
const inputStyle = {
  width: "100%",
  padding: "0.5rem",
  border: "1px solid var(--border, #ccc)",
  borderRadius: "4px",
  background: "var(--bg, #fff)",
  color: "var(--text, #000)",
  fontSize: "0.9rem",
  boxSizing: "border-box"
};
function primaryButtonStyle(busy) {
  return {
    width: "100%",
    marginTop: "0.5rem",
    padding: "0.6rem",
    background: "var(--accent, #4f46e5)",
    color: "#fff",
    border: "none",
    borderRadius: "4px",
    fontWeight: 600,
    cursor: busy ? "wait" : "pointer"
  };
}
function linkButtonStyle(busy) {
  return {
    width: "100%",
    marginTop: "0.5rem",
    padding: "0.4rem",
    background: "transparent",
    color: "var(--accent, #4f46e5)",
    border: "none",
    fontSize: "0.85rem",
    cursor: busy ? "wait" : "pointer",
    textDecoration: "underline"
  };
}
const subtleLinkStyle = {
  fontSize: "0.8rem",
  color: "var(--text-muted, #888)",
  textDecoration: "underline",
  background: "transparent",
  border: "none",
  cursor: "pointer"
};
const hintStyle = {
  margin: "0 0 0.5rem",
  fontSize: "0.75rem",
  color: "var(--text-muted, #888)"
};
function secondaryButtonStyle(disabled) {
  return {
    display: "flex",
    alignItems: "center",
    justifyContent: "center",
    gap: "0.5rem",
    width: "100%",
    padding: "0.6rem",
    background: "var(--bg-surface-2, #f3f4f6)",
    border: "1px solid var(--border, #ccc)",
    borderRadius: "4px",
    color: "var(--text, #000)",
    fontSize: "0.875rem",
    textDecoration: "none",
    fontWeight: 500,
    cursor: disabled ? "not-allowed" : "pointer",
    opacity: disabled ? 0.6 : 1
  };
}
const oauthBtnStyle = secondaryButtonStyle(false);
export {
  hintStyle,
  inputStyle,
  labelStyle,
  linkButtonStyle,
  oauthBtnStyle,
  primaryButtonStyle,
  secondaryButtonStyle,
  subtleLinkStyle
};
