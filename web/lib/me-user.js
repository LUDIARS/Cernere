function toAuthUser(me) {
  const name = (me.name ?? me.displayName ?? "").trim();
  return { id: me.id, name, email: me.email || "", role: me.role };
}
export {
  toAuthUser
};
