import { jsx } from "/vendor/jsx.js";
import { useEffect, useRef, useState } from "/vendor/react.js";
import { createCompositePkce, compositeLoginUrl } from "./pkce.js";
function CompositeLoginFrame({ cernereUrl, clientId, onAuthCode, onError, style }) {
  const frame = useRef(null);
  const completedSource = useRef(null);
  const [request, setRequest] = useState(null);
  useEffect(() => {
    let cancelled = false;
    setRequest(null);
    void createCompositePkce().then((pkce) => {
      const url = compositeLoginUrl(cernereUrl, { ...pkce, clientId });
      url.searchParams.set("origin", window.location.origin);
      url.searchParams.set("embedded", "1");
      if (!cancelled) setRequest({ ...pkce, source: url.toString(), expectedOrigin: url.origin });
    }).catch((error) => {
      if (!cancelled) onError?.(error instanceof Error ? error : new Error("ログインを開始できませんでした"));
    });
    return () => {
      cancelled = true;
    };
  }, [cernereUrl, clientId]);
  useEffect(() => {
    if (!request) return;
    const { source, expectedOrigin } = request;
    const receive = (event) => {
      if (completedSource.current === source || event.origin !== expectedOrigin || event.source !== frame.current?.contentWindow) return;
      const data = event.data;
      if (!data || typeof data !== "object" || !("type" in data) || data.type !== "cernere:auth" || !("authCode" in data) || typeof data.authCode !== "string" || !data.authCode || !("state" in data) || data.state !== request.state) return;
      completedSource.current = source;
      void Promise.resolve().then(() => onAuthCode(data.authCode, request.codeVerifier)).catch((error) => {
        onError?.(error instanceof Error ? error : new Error("ログインを完了できませんでした"));
      });
    };
    window.addEventListener("message", receive);
    return () => window.removeEventListener("message", receive);
  }, [request, onAuthCode, onError]);
  if (!request) return null;
  return jsx(
    "iframe",
    {
      ref: frame,
      src: request.source,
      title: "Cernere ログイン",
      allow: "publickey-credentials-get; publickey-credentials-create; camera",
      sandbox: "allow-scripts allow-same-origin allow-forms",
      style: { width: "100%", height: "min(800px, 90vh)", minHeight: 520, border: 0, ...style }
    }
  );
}
export {
  CompositeLoginFrame
};
