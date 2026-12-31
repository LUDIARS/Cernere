function passkeyAbortOutcome(args) {
  return args.manual && args.canCreate ? "create" : "fallback";
}
export {
  passkeyAbortOutcome
};
