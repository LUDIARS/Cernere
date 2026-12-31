const RETURN_PARAM = "return";
function safeReturnPath(value) {
  if (!value || !value.startsWith("/") || value.startsWith("//") || value.startsWith("/\\")) return "/";
  return value;
}
function onboardingUrl(returnTo) {
  const params = new URLSearchParams({ [RETURN_PARAM]: safeReturnPath(returnTo) });
  return `/onboarding?${params.toString()}`;
}
function startUrl(returnTo) {
  const params = new URLSearchParams({ [RETURN_PARAM]: safeReturnPath(returnTo) });
  return `/start?${params.toString()}`;
}
function readReturnPath(search) {
  return safeReturnPath(new URLSearchParams(search).get(RETURN_PARAM));
}
export {
  onboardingUrl,
  readReturnPath,
  safeReturnPath,
  startUrl
};
