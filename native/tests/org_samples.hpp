// Domain: organization-management
#pragma once
inline constexpr char org_samples[] = R"org(
[{"actor":"owner","additions":[{"role":"owner","error":""},{"role":"admin","error":""},{"role":"maintainer","error":""},{"role":"leader","error":""},{"role":"member","error":""},{"role":"unknown","error":"Unknown organization role: unknown"}]}
,{"actor":"admin","additions":[{"role":"owner","error":"Cannot assign a role above your own"},{"role":"admin","error":""},{"role":"maintainer","error":""},{"role":"leader","error":""},{"role":"member","error":""},{"role":"unknown","error":"Unknown organization role: unknown"}]}
,{"actor":"maintainer","additions":[{"role":"owner","error":"Cannot assign a role above your own"},{"role":"admin","error":""},{"role":"maintainer","error":""},{"role":"leader","error":""},{"role":"member","error":""},{"role":"unknown","error":"Unknown organization role: unknown"}]}
,{"actor":"leader","additions":[{"role":"owner","error":"Cannot assign a role above your own"},{"role":"admin","error":"Cannot assign a role above your own"},{"role":"maintainer","error":"Cannot assign a role above your own"},{"role":"leader","error":""},{"role":"member","error":""},{"role":"unknown","error":"Unknown organization role: unknown"}]}
,{"actor":"member","additions":[{"role":"owner","error":"Insufficient organization permissions"},{"role":"admin","error":"Insufficient organization permissions"},{"role":"maintainer","error":"Insufficient organization permissions"},{"role":"leader","error":"Insufficient organization permissions"},{"role":"member","error":"Insufficient organization permissions"},{"role":"unknown","error":"Insufficient organization permissions"}]}
,{"actor":"system_admin","additions":[{"role":"owner","error":""},{"role":"admin","error":""},{"role":"maintainer","error":""},{"role":"leader","error":""},{"role":"member","error":""},{"role":"unknown","error":"Unknown organization role: unknown"}]}
])org";
