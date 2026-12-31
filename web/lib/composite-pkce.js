import { createCompositePkce } from "/composite/index.js";
async function createPkceRequest() {
  return createCompositePkce();
}
function readCompositeLoginRequest(search) {
  const params = new URLSearchParams(search);
  const client_id = params.get("client_id") ?? "";
  const code_challenge = params.get("code_challenge") ?? "";
  const state = params.get("state") ?? "";
  if (!client_id || !/^[A-Za-z0-9_-]{43}$/.test(code_challenge) || !/^[A-Za-z0-9_-]{32,512}$/.test(state)) return null;
  return { client_id, code_challenge, state, ...params.get("code_audience") === "kiosk" ? { code_audience: "kiosk" } : {} };
}
export {
  createPkceRequest,
  readCompositeLoginRequest
};
