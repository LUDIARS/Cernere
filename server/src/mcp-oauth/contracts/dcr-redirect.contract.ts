export default {
  post: (result: boolean, uri: string, hosts: ReadonlySet<string>): true | string => {
    const url = URL.canParse(uri) ? new URL(uri) : null;
    const host = /^https?:\/\/([a-z0-9.-]+)(?::\d+)?(?=[/?]|$)/i.exec(uri)?.[1]?.toLowerCase();
    const expected = !!url && uri === uri.trim() && !/[\s\\#]/u.test(uri)
      && /^https?:\/\/[^/]/i.test(uri) && !url.username && !url.password
      && host === url.hostname && hosts.has(host)
      && (url.protocol === "https:" || (url.protocol === "http:"
        && ["localhost", "127.0.0.1"].includes(url.hostname)));
    return result === expected || "redirect transport, authority or fragment policy failed";
  },
};
