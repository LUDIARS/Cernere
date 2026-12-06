export default {
  post: (result: string[], requested: readonly string[], allowed: readonly string[], consented: readonly string[]): true | string => {
    const expected = new Set(requested.filter((key) => allowed.includes(key) && consented.includes(key)));
    return result.length === expected.size && new Set(result).size === expected.size
      && result.every((key) => expected.has(key)) || "permission intersection mismatch";
  },
};
