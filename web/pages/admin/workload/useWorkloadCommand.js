import { useEffect, useRef, useState } from "/vendor/react.js";
import { wsClient } from "../../../lib/ws-client.js";
function useWorkloadCommand() {
  const [receipt, setReceipt] = useState(null);
  const [busy, setBusy] = useState(false);
  const [uncertain, setUncertain] = useState(false);
  const [message, setMessage] = useState("");
  const inFlight = useRef(false);
  const mounted = useRef(true);
  const timer = useRef(void 0);
  useEffect(() => {
    mounted.current = true;
    return () => {
      mounted.current = false;
      clearTimeout(timer.current);
    };
  }, []);
  const send = async (action, payload) => {
    if (inFlight.current || receipt || uncertain || !wsClient.connected) return;
    inFlight.current = true;
    setBusy(true);
    setMessage("");
    const markUncertain = () => {
      if (!mounted.current) return;
      setUncertain(true);
      setMessage("処理結果を確認できません。再送せず、管理者が監査記録と登録状態を確認してください。画面の再読み込みは再送の許可にはなりません。");
    };
    timer.current = setTimeout(markUncertain, 3e4);
    try {
      const result = await wsClient.sendCommand("workload_authority", action, payload);
      if (!mounted.current) return;
      setReceipt(result);
      setMessage("処理が完了しました。結果を確認してください。");
      setUncertain(false);
      inFlight.current = false;
    } catch {
      markUncertain();
    } finally {
      clearTimeout(timer.current);
      if (mounted.current) setBusy(false);
    }
  };
  return { receipt, busy, uncertain, message, send, dismiss: () => setReceipt(null) };
}
export {
  useWorkloadCommand
};
