# サービス別 MCP OAuth

Actio: `actio:2015c56a-d010-42c0-b3b6-e31149ba6f78`

Cernere は OAuth 認可コードと PKCE S256 を使い、利用者ごとに MCP 用のアクセスキーを発行する。grant は `client_id`、`connector_id`、Cernere の利用者、`project_key`、`resource` に結び付く。サービスは自分の project credentials で Cernere にオンライン照会する。

## クライアントとコネクタの登録

- 事前登録は既存の管理 WS `oidc_client.register` を使う。MCP 専用のクライアントは `mcp_only: true` を指定できる。公開クライアントは `token_endpoint_auth_method: "none"` を指定し、PKCE S256 を使う。機密クライアントは登録時の認証方式でトークンを交換する。既存クライアントで MCP を使う場合は、認可時に `resource` と MCP 権限を要求する。
- 動的登録は `POST /oidc/register` に JSON で `redirect_uris`、任意の `client_name`、`token_endpoint_auth_method` を送る。応答は 201。既定認証方式は `client_secret_basic`。公開クライアントには secret を発行しない。リダイレクト先は HTTPS が必須で、`localhost` と `127.0.0.1` には HTTP も使える。fragment、userinfo、未許可ホストは `400 invalid_redirect_uri`。認可とコード交換では URI の登録文字列と完全一致させる。
- `CERNERE_MCP_DCR_ALLOWED_HOSTS` はホスト名のカンマ区切り。未設定時は `claude.ai`、`chatgpt.com`、`localhost`、`127.0.0.1`、`FRONTEND_URL` と `CERNERE_PUBLIC_URL` のホストを許可する。明示した値は既定値を置き換える。サブドメインやワイルドカードへの展開は行わない。
- 管理者は `mcp_connector.create` で `project_key`、正確な HTTPS の `resource`、任意の `client_id`、`allowed_permissions`、任意の `require_device_challenge` と TTL を設定する。`client_id` 省略時はそのリソースの既定コネクタになる。同じリソースにクライアント固有設定があれば優先する。`list`、`update_permissions`、`set_active` も利用できる。更新と停止は `connector_id` を指定する。停止したコネクタの grant は失効し、再開後は新たな同意が必要になる。

## 認可と更新

1. `GET /oidc/authorize` に通常の authorization code リクエスト、単一の `resource`、空白区切りの `scope`（例 `mcp:dashboard:read mcp:events:read`）、PKCE S256 を指定する。任意の `target_project_key` は登録済みのコネクタと一致しなければならない。任意の `device_id` は同意する本人が所有する端末を指定する。
2. 同意画面で利用者が対象サービスと resource を確認して権限を選ぶ。`/api/auth/oidc/request` は表示対象を `mcp` に返す。`/api/auth/oidc/approve` の `mcp_permissions` に選択した権限を渡す。有効権限は要求、現在のコネクタ上限、本人の選択の共通集合。
3. `POST /oidc/token` で認可コードを交換する。任意の `resource` は認可時と一致させる。応答の `access_token` は `crma_`、`refresh_token` は `crmr_` で始まる。既定の access TTL は 1800 秒、refresh TTL は 2592000 秒。コネクタは短い TTL を選択できる。
4. 更新前に `POST /oidc/mcp/refresh/challenge` に `refresh_token`、`device_id`、`client_id` を送る。端末は ECDH P-256、HKDF-SHA256、AES-256-GCM で暗号化された 60 秒有効のチャレンジを復号する。更新リクエストの `grant_type=refresh_token` に `refresh_token` と、端末の `device_id`、`challenge_id`、復号した `challenge_response` を付ける。認証方式はコード交換時と同じ。
5. 交換成功時は新しい token のペアが返り、以前の access token は失効する。新しい refresh token は設定 TTL で発行する。使用済み refresh token の再送があれば、取引内で grant ファミリー全体を失効させる。チャレンジが必要な grant に証明を付けず更新した場合は `400 device_challenge_required` と `challenge_endpoint` が返る。同じチャレンジを再使用できない。

### 端末鍵とチャレンジの形式

ブリッジは端末上で P-256 鍵ペアを生成し、認証済み本人の WS `mcp_device.register` に base64url の SPKI DER `public_key` を送る。返された `device_id` を保存し、秘密鍵は端末上で保持する。本人は同じモジュールの `list` と `revoke` を利用できる。対応する既存 `device_credentials.proof_public_key` を使う場合は、本人とプロジェクトの一致、および失効・期限・認証世代も検証する。Cernere のブラウザー用署名鍵は生成時に ECDSA に限定されるため、そのブラウザーから更新するブリッジには ECDH が可能な MCP 端末鍵が必要になる。

チャレンジ応答の `ephemeral_public_key` は SPKI DER。公開鍵、IV、ciphertext、auth tag は base64url。端末秘密鍵とエフェメラル鍵の ECDH 共有秘密を HKDF-SHA256 へ渡す。salt は UTF-8 の `challenge_id`、info は UTF-8 の `cernere-mcp-refresh-challenge:<device_id>`、出力は 32 バイト。AES-256-GCM の AAD は UTF-8 の `<challenge_id>:<device_id>:<client_id>`、IV は 12 バイト、tag は 16 バイト。平文は `cernere-mcp-refresh:` と 32 バイトの乱数を base64url にした値の連結。Node.js ブリッジ用の参照関数は `server/src/mcp-oauth/challenge-crypto.ts` の `decryptMcpRefreshChallenge`。

Redis にはチャレンジの応答、対象 refresh token、端末鍵、クライアントに結び付く HMAC のみを保持し、`GETDEL` と定数時間比較で検証する。発行時点で端末を指定しなかった grant は、最初に成功した更新で端末に結び付く。refresh token は平文を保存せず、用途別 HMAC-SHA256 で PostgreSQL に保存する。

## 照会・失効

- `/.well-known/oauth-authorization-server` と `/.well-known/openid-configuration` は登録・照会・失効・チャレンジの URI と `refresh_token` を公開する。
- `POST /oidc/introspect` に `token` と任意の `resource` を送る。照会元サービスの Cernere project credentials は HTTP Basic または form の `client_id` / `client_secret` で送る。Cernere は無効な資格情報を 401 で拒否し、対象外・期限切れ・失効済みトークンや検証に必要な状態を確認できない場合は `{ "active": false }` を返す。サービスが複数のリソースを提供する場合は `resource` も指定する。成功時は `sub`、`cr_user_id`、`role`、`display_name`、`project_key`、`resource`、`client_id`、`connector_id`、`device_id`、`scope`、`permissions`、`exp`、`iat` を返す。
- `POST /oidc/revoke` に `token` と発行元 OAuth クライアントの資格情報を送る。本人は WS `mcp_grant.list` と `mcp_grant.revoke`（`grant_id` 必須）を利用できる。管理者は `user_id` を指定して他利用者を対象にできる。変更系の WS は通常の action proof を使う。監査上、一覧にはトークンやハッシュを含めない。
- PostgreSQL の grant を失効させてから Redis の access キーを削除する。照会は両方を検証するため、Redis キー削除が遅れても失効したアクセスを許可しない。

既存の OIDC RP は `openid`、認可コード、`id_token`、`userinfo` のフローを引き続き利用する。Cloudflare Access の企業接続が割り当てられているクライアントには企業認証固有の期限と claims があるため、MCP には専用クライアントを登録する。

[RFC 7591](https://www.rfc-editor.org/rfc/rfc7591.html) · [RFC 8707](https://www.rfc-editor.org/rfc/rfc8707.html) · [RFC 8414](https://www.rfc-editor.org/rfc/rfc8414.html) · [RFC 7662](https://www.rfc-editor.org/rfc/rfc7662.html) · [RFC 7009](https://www.rfc-editor.org/rfc/rfc7009.html)
