// Domain: project-data
// Node 版で作った値。Node 版は消したので、直すときはここを直す。
#pragma once
inline constexpr auto schema_samples = R"node({
  "defaults": [
    {
      "type": "text",
      "value": "a'b\\c 日本語",
      "sql": "E'a''b\\\\c 日本語'"
    },
    {
      "type": "integer",
      "value": " +00023 ",
      "sql": "23"
    },
    {
      "type": "bigint",
      "value": "-9223372036854775808",
      "sql": "-9223372036854775808"
    },
    {
      "type": "boolean",
      "value": "TrUe",
      "sql": "true"
    },
    {
      "type": "timestamp",
      "value": "2026-07-08T14:15:16.123456+09:00",
      "sql": "E'2026-07-08T14:15:16.123456+09:00'::timestamptz"
    },
    {
      "type": "uuid",
      "value": "abcdef00-1234-4321-8000-000000000001",
      "sql": "E'abcdef00-1234-4321-8000-000000000001'::uuid"
    },
    {
      "type": "json",
      "value": "{\"n\":9999999999999999999}",
      "sql": "E'{\"n\":9999999999999999999}'::jsonb"
    },
    {
      "type": "integer",
      "value": "2147483648",
      "error": "Integer default is out of range"
    },
    {
      "type": "bigint",
      "value": "-9223372036854775809",
      "error": "Integer default is out of range"
    },
    {
      "type": "integer",
      "value": "1.5",
      "error": "Default must be an integer literal"
    },
    {
      "type": "text",
      "value": "\u0000",
      "error": "Invalid default value"
    },
    {
      "type": "boolean",
      "value": "yes",
      "error": "Default must be true or false"
    },
    {
      "type": "json",
      "value": "{",
      "error": "Default must be valid JSON"
    },
    {
      "type": "uuid",
      "value": "1",
      "error": "Default must be a UUID literal"
    },
    {
      "type": "timestamp",
      "value": "2026-01-01",
      "error": "Default must be an ISO timestamp with timezone"
    }
  ],
  "submitted": {
    "service_operations": [],
    "hub_url": "",
    "onsite_mfa": {},
    "consent_mode": "off",
    "profile_access": {},
    "identity_claims": [],
    "service_scopes": [],
    "data_sharing": [],
    "composite_origins": []
  },
  "submittedAdminOwned": [
    "data_sharing",
    "identity_claims",
    "service_scopes",
    "profile_access",
    "onsite_mfa",
    "consent_mode",
    "composite_origins",
    "hub_url",
    "service_operations"
  ]
})node";
