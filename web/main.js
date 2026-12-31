import { jsx } from "/vendor/jsx.js";
import { StrictMode } from "/vendor/react.js";
import { createRoot } from "/vendor/dom.js";
import { QueryClient, QueryClientProvider } from "/vendor/query.js";
import App from "./App.js";
if (window.self !== window.top || window.location.pathname.startsWith("/composite/")) {
  document.documentElement.dataset.compositeTheme = "device";
}
if (window.self !== window.top) document.documentElement.dataset.compositeEmbedded = "true";
const queryClient = new QueryClient({
  defaultOptions: {
    queries: {
      staleTime: 3e4,
      retry: 1
    }
  }
});
createRoot(document.getElementById("root")).render(
  jsx(StrictMode, { children: jsx(QueryClientProvider, { client: queryClient, children: jsx(App, {}) }) })
);
