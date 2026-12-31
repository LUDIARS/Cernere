const VOB_PARAM = "vob";
function readVobToken(search) {
  const value = new URLSearchParams(search).get(VOB_PARAM);
  if (!value || value.length < 20 || value.length > 200 || !/^[A-Za-z0-9_-]+$/.test(value)) return null;
  return value;
}
export {
  VOB_PARAM,
  readVobToken
};
