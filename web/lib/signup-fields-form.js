function initialSignupValues(fields) {
  return Object.fromEntries(fields.map((field) => [field.column, field.value]));
}
function isSignupFieldVisible(field, values) {
  return !field.visibleWhen || values[field.visibleWhen.column] === field.visibleWhen.value;
}
function requiredFilled(fields, values) {
  return fields.every((field) => {
    if (!isSignupFieldVisible(field, values) || !field.required) return true;
    const value = values[field.column];
    if (field.options && !field.options.some((option) => option.value === value)) return false;
    if (field.minimum !== void 0) {
      const number = typeof value === "number" ? value : typeof value === "string" && /^-?\d+$/.test(value.trim()) ? Number(value.trim()) : Number.NaN;
      if (!Number.isSafeInteger(number) || number < field.minimum) return false;
    }
    return value !== null && value !== void 0 && !(typeof value === "string" && value.trim() === "");
  });
}
export {
  initialSignupValues,
  isSignupFieldVisible,
  requiredFilled
};
