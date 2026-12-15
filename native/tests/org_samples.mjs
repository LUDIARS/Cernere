// Node 24. Generate with node native/tests/org_samples.mjs > native/tests/org_samples.hpp
import { ORG_ROLES, canManageOrg, decideAdd } from "../../server/src/org/role-policy.ts";

const rows = [...ORG_ROLES, "system_admin"].map(actor => ({
  actor,
  email: canManageOrg(actor),
  additions: [...ORG_ROLES, "unknown"].map(role => ({
    role,
    error: decideAdd(actor, role).reason ?? "",
  })),
}));
console.log('#pragma once\ninline constexpr char org_samples[] = R"org(');
for (const [i, row] of rows.entries()) {
  console.log((i ? "," : "[") + JSON.stringify(row));
}
console.log('])org";');
