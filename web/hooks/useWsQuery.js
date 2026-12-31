import { useQuery, useMutation } from "/vendor/query.js";
import { wsClient } from "../lib/ws-client.js";
function useWsQuery(queryKey, module, action, payload, options) {
  return useQuery({
    queryKey,
    queryFn: () => wsClient.sendCommand(module, action, payload),
    enabled: wsClient.connected,
    ...options
  });
}
function useWsMutation(module, action, options) {
  return useMutation({
    mutationFn: (payload) => wsClient.sendCommand(module, action, payload),
    ...options
  });
}
export {
  useWsMutation,
  useWsQuery
};
