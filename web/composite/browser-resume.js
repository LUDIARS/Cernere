function installBrowserResumeReload(options) {
  const { window: win, document: doc } = options;
  const now = options.now ?? Date.now;
  const maxHiddenMs = options.maxHiddenMs ?? 6e4;
  let hiddenAt = doc.visibilityState === "hidden" ? now() : null;
  let pending = false;
  let reloading = false;
  const recover = () => {
    if (!pending || reloading || doc.visibilityState !== "visible" || !win.navigator.onLine) return;
    if (!options.canReload()) {
      pending = false;
      return;
    }
    reloading = true;
    options.reload();
  };
  const resume = (restored) => {
    if (doc.visibilityState !== "visible") {
      pending ||= restored;
      return;
    }
    const wasHidden = hiddenAt !== null;
    const expired = hiddenAt !== null && now() - hiddenAt >= maxHiddenMs;
    hiddenAt = null;
    pending ||= restored || expired || wasHidden && options.isConnectionStale();
    recover();
  };
  const onVisibility = () => {
    if (doc.visibilityState === "hidden") hiddenAt ??= now();
    else resume(false);
  };
  const onPageHide = () => {
    hiddenAt ??= now();
  };
  const onPageShow = (event) => resume(event.persisted);
  win.addEventListener("pageshow", onPageShow);
  win.addEventListener("pagehide", onPageHide);
  win.addEventListener("online", recover);
  doc.addEventListener("visibilitychange", onVisibility);
  return () => {
    win.removeEventListener("pageshow", onPageShow);
    win.removeEventListener("pagehide", onPageHide);
    win.removeEventListener("online", recover);
    doc.removeEventListener("visibilitychange", onVisibility);
  };
}
export {
  installBrowserResumeReload
};
