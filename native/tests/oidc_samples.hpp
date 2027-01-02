// Domain: oidc-provider
// Node 版で作った値。Node 版は消したので、直すときはここを直す。
#pragma once
#include <string_view>
// 1 つの文字列リテラルの長さの上限を避けて分ける。
inline constexpr std::string_view oidc_samples =
    R"node({
 "issuer": "https://cernere.example.com",
 "kid": "oidc-fixture",
 "jwk": {
  "kty": "RSA",
  "n": "o86EdsKVjzduZMlnKbHDv-CXWe6EdV-NdYdprd2qS_Y9Kv7pVcPPTqfgn7uTh5IPGySmjjEsKBw0bZmIpoxBm5DbiIPQ0vTTOEyzQkBO4uBqGsIBMOfOIqdEpskCqtqGeAEXdDhaC-7xFgNQ3AtyCpihxv3CVEbQ5einNlrVEBElTmnJuDW8NPHT92EO-pVBO_P06XYf3Zi4qlpD6a-XDDzjNIzwQc1utRWGzazrXgHcHQ3DNw9YdJnwgVMqRV9c_sXXw-Xi1Ftvy5_B3vlfYlBGo7HycE_wLRAYHkxo0PkG_FPWciyfV7ogiFMPn1LfgvIW4dkHMAq7-EFoBDjkmQ",
  "e": "AQAB"
 },
 "claims": {
  "sub": "aaaaaaaa-0000-4000-8000-000000000001",
  "email": "a@example.com",
  "email_verified": true,
  "name": "日本 太郎",
  "preferred_username": "alice",
  "picture": "https://example.com/a.png",
  "iss": "https://cernere.example.com",
  "aud": "oidc_client",
  "nonce": "n/\"1"
 },
 "token": "eyJhbGciOiJSUzI1NiIsInR5cCI6IkpXVCIsImtpZCI6Im9pZGMtZml4dHVyZSJ9.eyJzdWIiOiJhYWFhYWFhYS0wMDAwLTQwMDAtODAwMC0wMDAwMDAwMDAwMDEiLCJlbWFpbCI6ImFAZXhhbXBsZS5jb20iLCJlbWFpbF92ZXJpZmllZCI6dHJ1ZSwibmFtZSI6IuaXpeacrCDlpKrpg44iLCJwcmVmZXJyZWRfdXNlcm5hbWUiOiJhbGljZSIsInBpY3R1cmUiOiJodHRwczovL2V4YW1wbGUuY29tL2EucG5nIiwiaXNzIjoiaHR0cHM6Ly9jZXJuZXJlLmV4YW1wbGUuY29tIiwiYXVkIjoib2lkY19jbGllbnQiLCJub25jZSI6Im4vXCIxIiwiaWF0IjoxNzAwMDAwMDAwLCJleHAiOjE3MDAwMDM2MDB9.A0qNa6vYVTQcXzCxpFTHPZhc-DSM9KTZ1jcy7ZgYWOWcv5AS885o_pVLY9-iggZASa8wP6FtoPZcdJhPb1_C76iV22v_LxE1e1C5oeZcyQF9q__PX7AAgJC8E7hb3Lrw8w3pp4NvBTSmIHU7pNxaVb_m5e5tPsRYg6hUMTPLTNKxXEgxiGkNs_CXRrK_sDwrL9qwp1WlOl-rG0NhN-9-FEG-AFvaZVYPLaBniYjTsMDse8XsAk63SPWbuqskFTjOfp2sSIYdPRhy3gkJY35WDZqz6-eWlGWwDbvlRy5UD9_sNUacZzLt283jgn-RBnwPm_E_BJk5_lzSAoVGVKloTw",
 "discovery": {
  "issuer": "https://cernere.example.com",
  "authorization_endpoint": "https://cernere.example.com/oidc/authorize",
  "token_endpoint": "https://cernere.example.com/oidc/token",
  "userinfo_endpoint": "https://cernere.example.com/oidc/userinfo",
  "jwks_uri": "https://cernere.example.com/.well-known/jwks.json",
  "response_types_supported": [
   "code"
  ],
  "registration_endpoint": "https://cernere.example.com/oidc/register",
  "introspection_endpoint": "https://cernere.example.com/oidc/introspect",
  "introspection_endpoint_auth_methods_supported": [
   "client_secret_basic",
   "client_secret_post"
  ],
  "revocation_endpoint": "https://cernere.example.com/oidc/revoke",
  "revocation_endpoint_auth_methods_supported": [
   "client_secret_basic",
   "client_secret_post",
   "none"
  ],
  "mcp_refresh_challenge_endpoint": "https://cernere.example.com/oidc/mcp/refresh/challenge",
  "grant_types_supported": [
   "authorization_code",
   "refresh_token"
  ],
  "subject_types_supported": [
   "public"
  ],
  "id_token_signing_alg_values_supported": [
   "RS256"
  ],
  "scopes_supported": [
   "openid",
   "email",
   "profile"
  ],
  "token_endpoint_auth_methods_supported": [
   "client_secret_basic",
   "client_secret_post",
   "none"
  ],
  "code_challenge_methods_supported": [
   "S256"
  ],
  "claims_supported": [
   "sub",
   "iss",
   "aud",
   "exp",
   "iat",
   "nonce",
   "auth_time",
   "amr",
   "cr_user_id",
   "cr_auth_revision",
   "cr_connection_revision",
   "cr_project",
   "cr_organization",
   "cr_organization_role",
   "email",
   "email_verified",
   "cr_access_email",
   "name",
   "preferred_username",
   "picture"
  ]
 },
 "claimCases": [
  {
   "user": {
    "id": "aaaaaaaa-0000-4000-8000-000000000001",
    "email": "a@example.com",
    "displayName": "日本 太郎",
    "login": "alice",
    "avatarUrl": "https://example.com/a.png",
    "hasVerifiedIdentity": true
   },
   "scope": [
    "openid"
   ],
   "claims": {
    "sub": "aaaaaaaa-0000-4000-8000-000000000001"
   }
  },
  {
   "user": {
    "id": "aaaaaaaa-0000-4000-8000-000000000001",
    "email": "a@example.com",
    "displayName": "日本 太郎",
    "login": "alice",
    "avatarUrl": "https://example.com/a.png",
    "hasVerifiedIdentity": true
   },
   "scope": [
    "openid",
    "email"
   ],
   "claims": {
    "sub": "aaaaaaaa-0000-4000-8000-000000000001",
    "email": "a@example.com",
    "email_verified": true
   }
  },
  {
   "user": {
    "id": "aaaaaaaa-0000-4000-8000-000000000001",
    "email": "a@example.com",
    "displayName": "日本 太郎",
    "login": "alice",
    "avatarUrl": "https://example.com/a.png",
    "hasVerifiedIdentity": false
   },
   "scope": [
    "email"
   ],
   "claims": {
    "sub": "aaaaaaaa-0000-4000-8000-000000000001",
    "email": "a@example.com",
    "email_verified": false
   }
  },
  {
   "user": {
    "id": "aaaaaaaa-0000-4000-8000-000000000001",
    "email": null,
    "displayName": "日本 太郎",
    "login": "alice",
    "avatarUrl": "https://example.com/a.png",
    "hasVerifiedIdentity": true
   },
   "scope": [
    "openid",
    "email"
   ],
   "claims": {
    "sub": "aaaaaaaa-0000-4000-8000-000000000001",
    "cr_access_email": "aaaaaaaa-0000-4000-8000-000000000001@users.cernere.example.com"
   }
  },
  {
   "user": {
    "id": "aaaaaaaa-0000-4000-8000-000000000001",
    "email": null,
    "displayName": "日本 太郎",
    "login": "alice",
    "avatarUrl": "https://example.com/a.png",
    "hasVerifiedIdentity": true
   },
   "scope": [
    "openid"
   ],
   "claims": {
    "sub": "aaaaaaaa-0000-4000-8000-000000000001"
   }
  },
  {
   "user": {
    "id": "aaaaaaaa-0000-4000-8000-000000000001",
    "email": "a@example.com",
    "displayName": "",
    "login": "alice",
    "avatarUrl": null,
    "hasVerifiedIdentity": true
   },
   "scope": [
    "openid",
    "profile"
   ],
   "claims": {
    "sub": "aaaaaaaa-0000-4000-8000-000000000001",
    "preferred_username": "alice"
   }
  }
 ],
 "scopeCases": [
  {
   "raw": "openid email offline_access profile",
   "out": [
    "openid",
    "email",
    "profile"
   ]
  },
  {
   "raw": "",
   "out": []
  },
  {
   "raw": " \t openid\nopenid ",
   "out": [
    "openid",
    "openid"
   ]
  },
  {
   "raw": "email",
   "out": [
    "email"
   ]
  }
 ],
 "hosts": [
  "claude.ai",
  "chatgpt.com",
  "localhost",
  "127.0.0.1",
  "frontend.example",
  "issuer.example"
 ],
 "redirects": [
  {
   "uri": "https://claude.ai/cb",
   "ok": true
  },
  {
   "uri": "https://CHATGPT.COM/cb",
   "ok": true
  },
  {
   "uri": "http://127.0.0.1:8372/cb",
   "ok": true
  },
  {
   "uri": "http://localhost/cb?x=1",
   "ok": true
  },
  {
   "uri": "https://frontend.example/cb",
   "ok": true
  },
  {
   "uri": "https://issuer.example",
   "ok": true
  },
  {
   "uri": "https://claude.ai?x",
   "ok": true
  },
  {
   "uri": "https://claude.ai.evil.test/cb",
   "ok": false
  },
  {
   "uri": "https://claude.ai@evil.test/cb",
   "ok": false
  },
  {
   "uri": "https://@claude.ai/cb",
   "ok": false
  },
  {
   "uri": "https://claude.ai/cb#",
   "ok": false
  },
  {
   "uri": "https://claude.ai\\@example.test/cb",
   "ok": false
  },
  {
   "uri": "http://claude.ai/cb",
   "ok": false
  },
  {
   "uri": "http://127.1/cb",
   "ok": false
  },
  {
   "uri": "http://2130706433/cb",
   "ok": false
  },
  {
   "uri": "https://%63laude.ai/cb",
   "ok": false
  },
  {
   "uri": "https:///claude.ai/cb",
   "ok": false
  },
  {
   "uri": " https://claude.ai/cb",
   "ok": false
  },
  {
   "uri": "https://claude.ai:443/cb",
   "ok": true
  },
  {
   "uri": "https://claude.ai:99999/cb",
   "ok": false
  },
  {
   "uri": "ftp://claude.ai/cb",
   "ok": false
  },
  {
   "uri": "https://claude.ai/a b",
   "ok": false
  },
  {
   "uri": "claude.ai/cb",
   "ok": false
  },
  {
   "uri": "",
   "ok": false
  }
 ],
 "resources": [
  {
   "uri": "https://service.example/mcp",
   "ok": true
  },
  {
   "uri": "https://service.example/mcp#",
   "ok": false
  },
  {
   "uri": "http://service.example/mcp",
   "ok": false
  },
  {
   "uri": "https://u@service.example/mcp",
   "ok": false
  },
  {
   "uri": "https://service.example/a b",
   "ok": false
  },
  {
   "uri": "https://service.example\\mcp",
   "ok": false
  },
  {
   "uri": "not a url",
   "ok": false
  },
  {
   "uri": "https://service.example/xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx)node"
    R"node(xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx",
   "ok": false
  }
 ],
 "permissions": [
  {
   "key": "mcp:dashboard:read",
   "ok": true
  },
  {
   "key": "mcp:dash_board-1:write",
   "ok": true
  },
  {
   "key": "MCP:a:b",
   "ok": false
  },
  {
   "key": "mcp:a",
   "ok": false
  },
  {
   "key": "mcp:a:b:c",
   "ok": false
  },
  {
   "key": "1mcp:a:b",
   "ok": false
  },
  {
   "key": "mcp::b",
   "ok": false
  },
  {
   "key": "openid",
   "ok": false
  },
  {
   "key": "mcp:a:b\n",
   "ok": false
  }
 ],
 "query": [
  {
   "base": "https://app.example/cb",
   "params": {
    "code": "c+/= &",
    "state": "日本 s"
   },
   "url": "https://app.example/cb?code=c%2B%2F%3D+%26&state=%E6%97%A5%E6%9C%AC+s"
  },
  {
   "base": "https://app.example/cb?a=1&state=old&state=older&b=%20x",
   "params": {
    "code": "c",
    "state": "new"
   },
   "url": "https://app.example/cb?a=1&state=new&b=+x&code=c"
  },
  {
   "base": "https://APP.example:443",
   "params": {
    "error": "access_denied",
    "state": ""
   },
   "url": "https://app.example/?error=access_denied"
  },
  {
   "base": "http://localhost:3000/cb?keep=~%21",
   "params": {
    "code": "1"
   },
   "url": "http://localhost:3000/cb?keep=%7E%21&code=1"
  },
  {
   "base": "https://app.example/cb?keep=~%21",
   "params": {
    "state": ""
   },
   "url": "https://app.example/cb?keep=~%21"
  }
 ],
 "challenge": {
  "devicePublic": "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE2tC2U5QiHPmwUeH-yleH0Jjf5jf8kLnvlF0MN3JYEYBScaBGHNuCUtYfHEVvo-WasfRbM6zPX1g4ngV3uJkLsw",
  "plaintext": "cernere-mcp-refresh:ppppppppppppppppppppppppppppppppppppppppppp",
  "clientId": "client-id",
  "envelope": {
   "challenge_id": "challenge-id",
   "algorithm": "ECDH-P256-HKDF-SHA256-AES256GCM",
   "device_id": "device-id",
   "ephemeral_public_key": "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE4fMwm_3DC5CmKff9l6COgike24uCKxfJ_yqyt9kLYM3DkqHuBSJuVakJaibhwSEH2cpxWBM1MtYQuPvbsqYhAQ",
   "iv": "EUnjz3lxczZQcRkC",
   "ciphertext": "8woZq3Pk0jEfbne2xfvlHQyFXWhD66pPDg8MbOM0tr1GrlER-lpNe7Oc37r9EGvB7yJ7jkbyxhxJRnW28R6p",
   "auth_tag": "DYeSG4jJ_SCKW8CtnA869A"
  }
 }
})node";
