function registeredServices(overviews) {
  return overviews.filter((o) => o.inUse).sort((a, b) => a.name.localeCompare(b.name, "ja"));
}
function formatDataValue(value) {
  if (value === null || value === void 0 || value === "") return "(未登録)";
  if (typeof value === "string") return value;
  if (typeof value === "number" || typeof value === "boolean") return String(value);
  return JSON.stringify(value);
}
export {
  formatDataValue,
  registeredServices
};
