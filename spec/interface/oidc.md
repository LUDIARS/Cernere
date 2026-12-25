---
title: OIDC と OAuth の API
type: interface
service: cernere
domain: oidc-provider
status: implemented
---

# OIDC と OAuth の API

Cernere のアカウントでほかのサービスへログインするための口と、AI の道具 (MCP クライアント) に利用者の権限を渡すための口を定める。
標準 (OpenID Connect、OAuth 2.0) の決めた口なので、パス、項目の名前、error の形は変えられない。

流れ、署名の鍵、claims の中身は [oidc-provider.md](../feature/oidc-provider.md)、MCP の権限、端末の確認、失効の決まりは
[mcp-oauth-auth.md](../feature/mcp-oauth-auth.md)、設定の手順は [設定手順](../setup/oidc-provider.md) にある。ここには、口ごとの形と拒否だけを書く。

実装 (全部の節に共通): `native/src/app/oidc_http.cpp`、`oidc.cpp`、`oidc_clients.cpp`、`oidc_scopes.cpp`、`oidc_keys.cpp`、`mcp.cpp`

## 共通の決まり

- すべて `単発`。DB、Redis、暗号の計算だけで答え、外のサービスは待たない。
- 署名の鍵が無いか、設定で止めているときは、どの口も `503 {"error":"oidc_disabled"}` を返す。
- 時刻は 1970 年からの秒、長さは秒。

| 決まり | 外のサービス向け (`/.well-known/`、`/oidc/`) | 同意の画面向け (`/api/auth/oidc/`) |
|---|---|---|
| 呼べる場所 | どの origin からでも (`Access-Control-Allow-Origin: *`) | Cernere の画面の origin だけ。資格を付けられる |
| error の形 | `{ error, error_description }`。`error` は標準の名前 | `{ error, code? }`。`error` は人が読む文 |
| 保存 | `no-store`。公開の情報だけ 300 秒 | `no-store` |
| 要求の形 | form (`application/x-www-form-urlencoded`) か JSON の object | JSON |

外のサービス向けの `POST` に共通の拒否:

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 400 | `invalid_request` | 本文が 32 KiB を超える、JSON が object でない、form に同じ名前が二つある、項目が文字列でない | 要求を直す |
| 401 | `invalid_client` | client の資格が合わない。`WWW-Authenticate: Basic` が付く | 資格を確かめる |

本文が 32 KiB を超えたときは 413 ではなく 400 になる。256 KiB を超えると、手前で 413 になる。
同意の画面向けの口でも、32 KiB を超えると `400 Request body too large`。

client の資格は、`Authorization: Basic` か、本文の `client_id` と `client_secret` の、**どちらか一方だけ**で送る。両方あれば 401。
公開の client (秘密を持たないもの) は `client_id` だけを送る。MCP だけに使える client は、登録した方式と違う送り方でも 401。

## 公開の情報

外のサービスが、口の場所と署名の公開鍵を知るために読む。

| 名前 | 口 | 認証と認可 | 副作用 | 使う相手 |
|---|---|---|---|---|
| [`oidc.discovery`](#oidcdiscovery) | `GET /.well-known/openid-configuration` | なし | なし | Cloudflare Access など、外の OIDC の client |
| [`oidc.authorization-server-metadata`](#oidcauthorization-server-metadata) | `GET /.well-known/oauth-authorization-server` | なし | なし | MCP クライアント |
| [`oidc.jwks`](#oidcjwks) | `GET /.well-known/jwks.json` | なし | なし | Cloudflare Access など、外の OIDC の client |

どれも 300 秒は手元に残してよい。

### oidc.discovery

発行者 (`issuer`)、各口の URL、使える scope と方式を返す。項目は OpenID Connect Discovery の決めたもの。要求の項目は無い。

受け入れケース: 読む → 200。`issuer` は設定した値で、`Cache-Control` は `public, max-age=300` ／ 鍵が無い → 503 `oidc_disabled`

### oidc.authorization-server-metadata

`oidc.discovery` と同じ中身を、OAuth の決めたパスで返す。登録、照会、失効、端末の確認の URL も入る。要求の項目は無い。

受け入れケース: 読む → `oidc.discovery` と同じ本文 ／ 鍵が無い → 503 `oidc_disabled`

### oidc.jwks

`id_token` を確かめる RSA の公開鍵を `{ keys: [...] }` で返す。秘密の部分は入らない。引退した鍵は、それで署名した token の期限まで残す。
知らない `kid` を見たら読み直すこと。

受け入れケース: 読む → 今の鍵が一つ以上。`alg` は `RS256` で、`d` は無い ／ 引退から 61 分たった鍵 → 出ない

## 認可とトークン

| 名前 | 口 | 認証と認可 | 副作用 | 使う相手 |
|---|---|---|---|---|
| [`oidc.authorize`](#oidcauthorize) | `GET /oidc/authorize` | 登録済みで有効な client と、登録と完全に同じ `redirect_uri` | あり。要求を Redis に 600 秒置く | `volputas`、Cloudflare Access、MCP クライアント (利用者のブラウザーを通す) |
| [`oidc.token`](#oidctoken) | `POST /oidc/token` | client の資格と、code か refresh token | あり。code を使い切り、token を作る | `volputas`、Cloudflare Access、MCP クライアント |
| [`oidc.userinfo`](#oidcuserinfo) | `GET /oidc/userinfo` | `Authorization: Bearer <access_token>`。`oidc.token` が OIDC 用に出したもの | なし | `volputas`、Cloudflare Access |

### oidc.authorize

利用者のブラウザーを、ログインと同意の画面へ送る。

| 要求 (query) | 必須 | 値域 |
|---|---|---|
| `client_id`、`redirect_uri` | 必須 | 登録済みの値。`redirect_uri` は文字列として完全に同じ |
| `response_type` | 必須 | `code` だけ |
| `scope` | 必須 | 空白で区切る。OIDC では `openid` を含む。MCP では権限の名前 |
| `state` | 任意 | そのまま返す。必ず付けて、戻ったときに比べること |
| `nonce` | 任意 | `id_token` に入れて返す |
| `code_challenge`、`code_challenge_method` | 条件つき | `S256` だけ。公開の client と MCP では必須。片方でもあれば確かめる |
| `prompt` | 任意 | `login`、`consent`、`select_account`、`none`。`none` は必ず断る |
| `max_age` | 任意 | 0 以上の整数。認証がそれより古ければ、ログインし直させる |
| `resource` | MCP で必須 | 一つだけ。登録した URL と完全に同じ |
| `target_project_key`、`device_id` | 任意 | MCP の宛先のサービスと、本人の端末 |

成功は 302 で、同意の画面へ送る。client に登録の無い scope は、黙って外す。

失敗の返し方は二つある。

- `client_id` か `redirect_uri` が合わないときは、送り返さずに 400 の HTML をその場で出す。
- それより後の誤りは、302 で `redirect_uri` に `error`、`error_description`、`state` を付けて返す。

| `error` (302) | 条件 | 復旧 |
|---|---|---|
| `unsupported_response_type` | `code` でない | 要求を直す |
| `invalid_scope` | `openid` が無い、または MCP で使える権限が一つも無い | scope を直す |
| `invalid_target` | MCP の `resource` か `target_project_key` が登録と合わない | 登録を確かめる |
| `invalid_request` | `S256` でない、`prompt` や `max_age` の誤り、`device_id` の形 | 要求を直す |
| `interaction_required` | `prompt=none` | `none` を外してやり直す |

受け入れケース:
- `redirect_uri` の末尾に `/` を足す → 400 の HTML。`Location` は無い
- `scope=email` だけ → 302 で `error=invalid_scope`、`state` は送ったまま
- `code_challenge_method=plain` → 302 で `error=invalid_request`

### oidc.token

code を token に換える。MCP では、refresh token で新しい token も受け取る。

| 要求 | `authorization_code` | `refresh_token` (MCP だけ) |
|---|---|---|
| `grant_type` | 必須 | 必須 |
| `code`、`redirect_uri` | 必須。`redirect_uri` は `oidc.authorize` と同じ値 | - |
| `code_verifier` | `code_challenge` を送ったなら必須 | - |
| `refresh_token` | - | 必須 |
| `resource` | 任意。送るなら同じ値 | 任意。送るなら同じ値 |
| `device_id`、`challenge_id`、`challenge_response` | `device_id` だけ任意 | 端末の確認が要る接続では必須 |

| 応答 (200) | OIDC | MCP |
|---|---|---|
| `access_token` | 32 字。`oidc.userinfo` にだけ使う | `crma_` で始まる。サービスの MCP の口に使う |
| `token_type` | `Bearer` | `Bearer` |
| `expires_in` | 3600 | 既定 1800。接続の設定で短くできる |
| `id_token` | RS256 の署名。期限は 3600 秒 | 無い |
| `refresh_token` | 無い | `crmr_` で始まる。既定 30 日 |
| `scope` | 許された scope | 許された権限 |

- code は 120 秒、一回だけ。refresh token も一回だけで、使うと前の access token も使えなくなる。
- **使った後の refresh token をもう一度送ると、その許可から出た token を全部失効させる。** 応答を受け取れなかったときも、同じものを送り直さず、
  認可からやり直す。同時に二つ送ることもしない。

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 400 | `unsupported_grant_type` | 上の二つでない | 要求を直す |
| 400 | `invalid_grant` | code か refresh token が無効、使用済み、期限切れ。`redirect_uri` か `code_verifier` が合わない。許した後にログインや資格が変わった | 認可からやり直す |
| 400 | `invalid_target` | `resource` が認可のときと違う | 値を直す |
| 400 | `invalid_scope` | 今は使える権限が残っていない | 管理者に確かめる |
| 400 | `device_challenge_required` | 端末の確認が要る。`challenge_endpoint` が付く | `oidc.refresh-challenge` を先に呼ぶ |
| 500 | `server_error` | DB か Redis の障害 | 時間を置く。code は使い切っていることがある |

受け入れケース:
- 正しい code を二回 → 一回目は 200、二回目は 400 `invalid_grant`
- `Basic` と本文の `client_secret` の両方 → 401 `invalid_client`
- 同じ refresh token を同時に二つ → 片方は `invalid_grant`。その許可の token は全部使えなくなる

### oidc.userinfo

access token の持ち主の情報を読む。要求の項目は無い。応答は `sub` と、許された scope に応じた項目
([claims](../feature/oidc-provider.md#4-claims))。

拒否は理由にかかわらず `401 {"error":"invalid_token"}` で、`WWW-Authenticate: Bearer error="invalid_token"` が付く。
**DB の障害でも 401 になる**ので、一度の 401 で利用者の登録を消さないこと。

受け入れケース: 出したばかりの token → `sub` は `id_token` と同じ ／ 利用者が全部の端末からログアウトした後 → 401

## MCP クライアントの登録と失効

| 名前 | 口 | 認証と認可 | 副作用 | 使う相手 |
|---|---|---|---|---|
| [`oidc.register`](#oidcregister) | `POST /oidc/register` | なし。許したホストの `redirect_uri` だけ | あり。MCP だけに使える client を作る | MCP クライアント |
| [`oidc.refresh-challenge`](#oidcrefresh-challenge) | `POST /oidc/mcp/refresh/challenge` | 有効な refresh token と、本人の端末 | あり。確認の値を 60 秒覚える | MCP クライアント (端末の側の中継) |
| [`oidc.revoke`](#oidcrevoke) | `POST /oidc/revoke` | token を受け取った client の資格 | あり。その許可の token を全部失効させる | MCP クライアント |

`oidc.register` と `oidc.refresh-challenge` は、口ごとに接続元 (IPv4 ならアドレス、IPv6 なら先頭 64 ビット) で数え、60 秒に 20 回と 120 回を
超えると `429 slow_down`。`oidc.revoke` は、名乗った client と接続元の組ごとに 60 秒に 600 回。DB か Redis の障害では、三つとも `503 server_error`。

### oidc.register

MCP クライアントが自分を登録する。本文は JSON。

| 要求の項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `redirect_uris` | 文字列の配列 | 必須 | 1〜10 件。許したホストの `https`。手元の機械だけ `http` も可 |
| `client_name` | 文字列 | 任意 | 1〜120 字。既定は `MCP client` |
| `token_endpoint_auth_method` | 文字列 | 任意 | `none`、`client_secret_basic` (既定)、`client_secret_post` |
| `grant_types` | 文字列の配列 | 任意 | `authorization_code` を含む。`refresh_token` を足してよい |
| `response_types` | 文字列の配列 | 任意 | `["code"]` |

応答は 201。`client_id`、`client_id_issued_at`、`client_name`、`redirect_uris`、`token_endpoint_auth_method`、`response_types`、
`grant_types` を返す。`none` でなければ `client_secret` と `client_secret_expires_at` (`0`、期限なし) も入る。
**`client_secret` はこの応答でしか見られない。**

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 400 | `invalid_redirect_uri` | 無い、多い、許していないホスト | URL を直すか、管理者がホストを許す |
| 400 | `invalid_client_metadata` | ほかの項目の誤り | 項目を直す |

受け入れケース:
- `token_endpoint_auth_method:"none"` → 201。`client_secret` は無い
- 許していないホスト → 400 `invalid_redirect_uri`
- 同じ接続元から 60 秒に 21 回 → 429 `slow_down`。別の接続元は通る

### oidc.refresh-challenge

token を新しくする前に、端末の鍵を持っていることを示す問題を受け取る。
要求は `refresh_token`、`device_id` (UUID)、`client_id` で、どれも必須。
応答は `challenge_id`、`algorithm`、`device_id`、`ephemeral_public_key`、`iv`、`ciphertext`、`auth_tag`、`expires_in` (60)。
解き方は [端末鍵とチャレンジの形式](../feature/mcp-oauth-auth.md#端末鍵とチャレンジの形式) にある。

端末か refresh token が合わなければ `400 invalid_grant`。問題は成否にかかわらず一回で使い切る。

受け入れケース: 登録の無い `device_id` → 400 `invalid_grant` ／ 間違えて答えた後に、同じ問題へ正しく答える → 400 `invalid_grant`

### oidc.revoke

持っている token を失効させる。
要求は `token` (必須。access token でも refresh token でもよい) と client の資格。応答は 200 で、本文は無い。
知らない token、ほかの client の token でも 200 になり、何も変わらない。

受け入れケース: 失効させた後の `oidc.introspect` → `active:false` ／ ほかの client の token → 200。token は使えるまま

## サービスからの照会

### oidc.introspect

MCP の口を持つサービスが、受け取った access token が今も使えるか、誰のものかを確かめる。

| 項目 | 内容 |
|---|---|
| 口 | `POST /oidc/introspect` |
| 認証と認可 | サービス (project) の `client_id` と `client_secret`。自分の project 宛ての token だけ |
| 副作用 | なし |
| 使う相手 | `corpus` (待ちの上限は 5 秒) |

要求は `token` と、任意の `resource`。応答は 200。

| 応答の項目 | 型 | 内容 |
|---|---|---|
| `active` | 真偽 | `false` なら、ほかの項目は無い |
| `sub`、`cr_user_id` | UUID | 利用者。同じ値 |
| `role`、`display_name` | 文字列 | 利用者の役割と表示名 |
| `project_key`、`resource`、`client_id`、`connector_id` | 文字列 | 許可の宛先と、受け取った client |
| `device_id` | UUID か `null` | 結び付いた端末 |
| `scope`、`permissions` | 文字列、文字列の配列 | 同じ権限を二つの形で |
| `exp`、`iat` | 整数 | 期限と発行の時刻 |

- **`active:false` の理由は返さない。** 期限切れ、失効、ほかのサービス宛てのほか、Cernere の DB や Redis の障害でも同じ答えになる。
- 資格の誤りは `401 invalid_client`。名乗った client と接続元の組ごとに 60 秒に 6000 回を超えると `429 slow_down`。

受け入れケース:
- 自分宛ての使える token → `active:true`。`permissions` は、今の接続で許されているものだけ
- ほかの project 宛ての token、合わない `resource` → `active:false`
- 端末を失効させた後 → `active:false`

## 同意の画面

利用者のブラウザーで、Cernere の画面が `oidc.authorize` の続きを進める。

| 名前 | 口 | 認証と認可 | 副作用 | 使う相手 |
|---|---|---|---|---|
| [`oidc.consent-request`](#oidcconsent-request) | `GET /api/auth/oidc/request?request_id=<番号>` | 任意。利用者の access token を付けると、その人の同意の状態も返す | なし | `browser` |
| [`oidc.approve`](#oidcapprove) | `POST /api/auth/oidc/approve` | 利用者の access token。利用許可を受けた人だけ | あり。同意を保存し、要求を使い切って code を作る | `browser` |
| [`oidc.deny`](#oidcdeny) | `POST /api/auth/oidc/deny` | なし。`request_id` を知っていること | あり。要求を使い切る | `browser` |

### oidc.consent-request

同意の画面に出すものを読む。要求は `request_id` (必須)。

| 応答の項目 | 型 | 内容 |
|---|---|---|
| `clientName`、`redirectUri` | 文字列 | 渡す相手と戻り先 |
| `scopes` | 文字列の配列 | 頼まれた scope |
| `reauthenticationRequired` | 真偽 | ログインしていないか、ログインし直しが要る |
| `authenticationMessage` | 文字列 | し直しの理由。無ければ欄が無い |
| `consent` | object か `null` | `mode`、`satisfied`、`view`。宣言の無い client と MCP では `null` |
| `mcp` | object | `projectKey`、`resource`、`permissions`。MCP のときだけ |

要求が無い、600 秒を過ぎた、使われた、client が止められたときは、どれも `404 Invalid or expired authorization request`。

受け入れケース: token なし → 200。`reauthenticationRequired` は `true` ／ 使えない token → 401 ／ 知らない番号 → 404

### oidc.approve

利用者が許したことを記録し、戻り先を受け取る。

| 要求の項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `request_id` | 文字列 | 必須 | `oidc.authorize` が付けた番号 |
| `recommended` | 文字列の配列 | 任意 | 任意の権限のうち、許すもの |
| `mcp_permissions` | 文字列の配列 | MCP で必須 | 許す権限を一つ以上 |

応答は `redirectTo:文字列`。画面はそこへ移る。URL には code が入るので、記録に残さない。

| status | `error` / `code` | 条件 | 復旧 |
|---|---|---|---|
| 400 | `Invalid or expired authorization request`、`Authorization request already used` | 期限切れか使用済み | 元のサービスからやり直す |
| 400 | `Select at least one MCP permission` | 権限が選ばれていない | 選んで送り直す。要求は残っている |
| 401 | 理由の文 | ログインし直しが要る | ログインし直して、同じ `request_id` で送る |
| 403 | `code` は `account_locked`、`federation_founder_detached`、`approval_required` | [利用許可の拒否](service-auth.md#利用許可の拒否) | 同じ |
| 403 | `code` は `consent_required` | 必須の権限が断られている | 同意してから送り直す |
| 403 | `OIDC client changed` など | client、MCP の接続、端末が変わった | 元のサービスからやり直す |

受け入れケース:
- 同じ `request_id` を二回 → 二回目は 400
- 利用許可を待っている人 → 403 `approval_required`。code は出ない
- 許していない scope がある → その scope を除いた code が出る

### oidc.deny

利用者が断ったことを、元のサービスへ伝える。要求は `request_id` (必須)。
応答は `redirectTo:文字列` で、`error=access_denied` と元の `state` が付く。要求が無いか使用済みなら `400 Invalid or expired authorization request`。

受け入れケース: 断る → `error=access_denied` ／ 断った後に `oidc.approve` → 400
