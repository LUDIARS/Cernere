export default {
  post: (result: boolean, grant: { projectKey: string; resource: string }, projectKey: string, resource?: string): true | string => {
    if (grant.projectKey !== projectKey) return !result || "different project accepted";
    if (resource !== undefined && grant.resource !== resource) return !result || "different resource accepted";
    return result || "matching audience rejected";
  },
};
