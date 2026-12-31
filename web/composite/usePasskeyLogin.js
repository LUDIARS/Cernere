import { useCallback, useEffect, useRef, useState } from "/vendor/react.js";
import {
  browserSupportsWebAuthn
} from "/vendor/webauthn.js";
import { startAuthentication } from "./resume-safe-webauthn.js";
function isPasskeyUserAbort(err) {
  if (!(err instanceof Error)) return false;
  return err.name === "NotAllowedError" || err.name === "AbortError";
}
function usePasskeyLogin({
  api,
  autoStartReady,
  onResponse,
  onError,
  onManualAbort
}) {
  const [phase, setPhase] = useState("idle");
  const [hasAttempted, setHasAttempted] = useState(false);
  const autoStartedRef = useRef(false);
  const inFlightRef = useRef(false);
  const aliveRef = useRef(true);
  useEffect(() => {
    aliveRef.current = true;
    return () => {
      aliveRef.current = false;
    };
  }, []);
  const onResponseRef = useRef(onResponse);
  const onErrorRef = useRef(onError);
  const onManualAbortRef = useRef(onManualAbort);
  onResponseRef.current = onResponse;
  onErrorRef.current = onError;
  onManualAbortRef.current = onManualAbort;
  const run = useCallback(async (manual) => {
    if (!api || inFlightRef.current) return;
    inFlightRef.current = true;
    setPhase("running");
    try {
      const begin = await api.passkeyLoginBegin({});
      const assertion = await startAuthentication({ optionsJSON: begin.options });
      const finish = await api.passkeyLoginFinish({
        challengeOwner: begin.challengeOwner,
        response: assertion
      });
      if (finish.error) throw new Error(finish.error);
      if (!aliveRef.current) return;
      setPhase("idle");
      onResponseRef.current(finish);
    } catch (err) {
      if (!aliveRef.current) return;
      setPhase("fallback");
      if (isPasskeyUserAbort(err)) {
        if (manual) onManualAbortRef.current?.();
        return;
      }
      onErrorRef.current(err instanceof Error ? err.message : "Passkey login failed");
    } finally {
      inFlightRef.current = false;
    }
  }, [api]);
  useEffect(() => {
    if (!api || !autoStartReady || autoStartedRef.current) return;
    autoStartedRef.current = true;
    setHasAttempted(true);
    if (!browserSupportsWebAuthn()) {
      setPhase("unsupported");
      return;
    }
    void run(false);
  }, [api, autoStartReady, run]);
  const start = useCallback(() => {
    if (!api) return;
    autoStartedRef.current = true;
    setHasAttempted(true);
    if (!browserSupportsWebAuthn()) {
      setPhase("unsupported");
      return;
    }
    void run(true);
  }, [api, run]);
  return { phase, hasAttempted, start };
}
export {
  isPasskeyUserAbort,
  usePasskeyLogin
};
