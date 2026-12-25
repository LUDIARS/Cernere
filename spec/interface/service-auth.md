---
title: サービスの認証とトークンの API
type: interface
service: cernere
domain: authentication
status: implemented
---

# サービスの認証とトークンの API

ほかのサービスのサーバーが、自分の資格を示してトークンを受け取る口と、利用者のログインを引き取る口を定める。
流れの説明は [認証フロー一覧](./auth-flows.md)、`service_scopes` の宣言は
[service 文脈の token](../feature/service-token.md)、登録の手順は [サービスの登録](../setup/service-registration.md) にある。

- すべて `単発` で、データベース、Redis、暗号の計算だけで答える。外のサービスは待たない。
- 応答は JSON。`/health`、`/api/health`、公開鍵の口を除いて `Cache-Control: no-store` を付ける。
- 400、401、403、413、429、500 などの共通の拒否は [README](./README.md#共通の拒否) にある。ここには、その API に固有のものだけを書く。
- 本文の JSON が壊れているか object でないときは、空の object として扱う (`auth.code.exchange-kiosk` だけは `400 Invalid JSON`)。
- 「接続元」は IPv4 ならアドレス、IPv6 なら先頭 64 ビットで数える。

## 共通の決まり

### 資格情報を受ける口の回数の上限

`auth.tool.login`、`auth.project.login`、`auth.service-token.issue`、`auth.launch-credential.issue` は、口ごとに別々に次を数える。

| 数えるもの | 上限 |
|---|---|
| 接続元ごとの要求 | 300 秒に 120 回 |
| `client_id` と接続元の組ごとの失敗 | 300 秒に 10 回。達すると、正しい秘密でも枠が明けるまで 429 |

### 利用許可の拒否

利用者をサービスへ渡す口は、次の順で利用許可を確かめる。以下の各 API では「利用許可の拒否」とだけ書く。

| status | `code` | 条件 | 復旧 |
|---|---|---|---|
| 403 | `account_locked` | アカウントか、連携の主のアカウントが止められている | 管理者に確かめる |
| 403 | `federation_founder_detached` | 自分の番号を残したまま連携から外れた | 連携に戻るか、連携を閉じる |
| 403 | `approval_required` | 主のアカウントが利用許可を待っている | Cernere の画面で申請し、許可を待つ |

## サーバーの資格で受け取るトークン

実装: `native/src/app/auth_http.cpp`

### auth.project.login

登録済みのサービス (project) が、自分のサーバーの資格で project token を受け取る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/login`、`grant_type` は `project_credentials` |
| 認証と認可 | 本文の `client_id` と `client_secret`。有効な project に限る |
| 副作用 | なし (認証の記録だけ) |
| 使う相手 | `actio`、`aedilis`、`bibliotheca`、`concordia`、`corpus`、`ostiarius`、`schedula`、`tendentia`、`tirocinium`、`volputas` |
| 回数の上限 | [資格情報を受ける口](#資格情報を受ける口の回数の上限)と同じ |

要求は `grant_type`、`client_id`、`client_secret` で、どれも空でない文字列、必須。

| 応答 (200) | 型 | 内容 |
|---|---|---|
| `tokenType` | 文字列 | `project` |
| `accessToken` | 文字列 | HS256 の署名。`/ws/project` と、project の資格が要る口に使う |
| `expiresIn` | 整数 | 3600 (秒) |
| `project` | object | `key`、`name`、`clientId`、`isActive` (常に `true`) |

token は発行時の資格の世代を持つ。`client_secret` を作り直すか project を止めると、期限の前でも使えなくなる。

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 410 | `login_method_retired` | `grant_type` が無い、知らない値、または本文が壊れている | [`auth.retired`](#authretired) と同じ形で返る。`grant_type` を直す |

| 入力 | 期待結果 |
|---|---|
| 正しい資格 | 200。`expiresIn` は 3600 |
| 違う秘密を 10 回送った後の、正しい秘密 | 429 |
| 本文が `{not json` | 410 |

### auth.tool.login

利用者が持つ道具 (tool client) が、自分の資格で tool token を受け取る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/login`、`grant_type` は `client_credentials` |
| 認証と認可 | 本文の `client_id` と `client_secret`。有効な tool client に限る |
| 副作用 | あり。tool client の最後に使った時刻を書く |
| 使う相手 | `cli` (公開リポに、呼ぶコードは見つからない) |
| 回数の上限 | [資格情報を受ける口](#資格情報を受ける口の回数の上限)と同じ |

要求は `auth.project.login` と同じ 3 項目。応答は `tokenType` (`tool`)、`accessToken`、`expiresIn` (3600)、
`client` (`id`、`name`、`clientId`、`ownerUserId`、`scopes`、`isActive`)。固有の拒否は `auth.project.login` と同じ。

| 入力 | 期待結果 |
|---|---|
| 正しい資格 | 200。`client.scopes` に登録済みの scope が入る |
| 止めた tool client の正しい資格 | 401 |
| `client_secret` が数値 | 400 |

### auth.service-token.issue

利用者のいない処理で、あるサービスが別のサービスを呼ぶための短い token を受け取る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/service-token` |
| 認証と認可 | 本文の project の資格。呼ぶ側の project に `service_scopes` の宣言があること |
| 副作用 | なし |
| 使う相手 | `calliope`、`discutere`、`volputas` |
| 回数の上限 | [資格情報を受ける口](#資格情報を受ける口の回数の上限)と同じ |

| 要求 | 型 | 必須 | 値域 |
|---|---|---|---|
| `client_id`、`client_secret` | 文字列 | 必須 | 呼ぶ側の project の資格 |
| `target_project_key` | 文字列 | 必須 | 呼ばれる側の project の `key`。前後の空白は除く |

| 応答 (200) | 型 | 内容 |
|---|---|---|
| `tokenType` | 文字列 | `service` |
| `accessToken` | 文字列 | PASETO v4.public。`kind` は `service` |
| `expiresIn` | 整数 | 900 (秒) |
| `subject`、`audience` | 文字列 | 呼ぶ側と呼ばれる側の `storage_slug` |
| `scope` | 文字列の配列 | 呼ぶ側の宣言。重複を除き、昇順 |
| `alg` | 文字列 | `EdDSA` |

| status | 条件 | 復旧 |
|---|---|---|
| 404 | 呼ばれる側の project が無いか、止まっている | `key` を確かめる |
| 403 | 呼ぶ側に `service_scopes` の宣言が無い | 管理者が宣言を足す |
| 503 | 署名の鍵が設定されていない | 運用者が鍵を入れる |

| 入力 | 期待結果 |
|---|---|
| 宣言のある project の正しい資格 | 200。`scope` は宣言の内容で、要求からは変えられない |
| 無い `target_project_key` | 404 |
| 宣言の無い project | 403 |

### auth.project-token.issue

ログイン中の利用者を、指定したサービスへ示すための短い token を受け取る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/project-token` |
| 認証と認可 | 利用者の access token (`Authorization: Bearer`) と、利用許可 |
| 副作用 | なし。現地の本人確認が要る project では、確認の券を作るか、一度だけ使う |
| 使う相手 | `tirocinium` (Node 版だけ) |
| 回数の上限 | 利用者と project の組ごとに 60 秒に 60 回 |

| 要求 | 型 | 必須 | 値域 |
|---|---|---|---|
| `project_key` | 文字列 | 必須 | 有効な project の `key`。無いときだけ、古い名前の `project_id` を読む |
| `hub_url` | 文字列 | 必須 | token の `aud` に入る受け手の URL。前後の空白は除く |
| `mfaToken` | 文字列 | 任意 | 現地の本人確認の券。手順は[サービスの登録](../setup/service-registration.md) §3 |

応答 (200) は `tokenType` (`user_for_project`)、`accessToken` (PASETO v4.public)、`expiresIn` (900)、`projectKey`、
`userId` (連携していれば連携の番号)、`displayName`、`audience`、`alg` (`EdDSA`)。

| status | `error` / `code` | 条件 | 復旧 |
|---|---|---|---|
| 403 | 利用許可の拒否 | [共通の決まり](#利用許可の拒否) | 同左 |
| 404 | 文言だけ | project が無いか、止まっている | `project_key` を確かめる |
| 403 | `onsite_mfa_required` | 現地の本人確認が要る。応答に `mfaRequired`、`mfaToken`、`mfaMethods` が付く | 現地で確認し、`mfaToken` を付けて送り直す |
| 409 | `onsite_pending` | 現地の確認がまだ終わっていない | 確認を待って、同じ要求を送り直す |
| 403 | 文言だけ | 券か `hub_url` が、今の project の設定と合わない | 券を取り直す |
| 503 | 文言だけ | 現地の本人確認の設定が壊れている | 管理者が設定を直す |

署名の鍵が無いサーバーでは 500 になる。

| 入力 | 期待結果 |
|---|---|
| 許可済みの利用者、有効な project、`hub_url` | 200。`aud` は前後の空白を除いた `hub_url` |
| `hub_url` が無い | 400 |
| 利用許可を待っている利用者 | 403、`approval_required` |

### auth.launch-credential.issue

起動を任されたサービス (issuer) が、これから起動するサービスの秘密を、起動ごとの新しい値に替える。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/project-launch-credential` |
| 認証と認可 | 本文の issuer の資格。issuer と対象の組が、発行の許可に登録されていること |
| 副作用 | あり。対象の秘密と資格の世代を替え、前の起動の履歴を失効にし、このプロセスにある古い世代の `/ws/project` の接続を閉じる |
| 使う相手 | `excubitor` |
| 回数の上限 | [資格情報を受ける口](#資格情報を受ける口の回数の上限)と同じ |

| 要求 | 型 | 必須 | 値域 |
|---|---|---|---|
| `client_id`、`client_secret` | 文字列 | 必須 | issuer の資格 |
| `target_project_key` | 文字列 | 必須 | 起動するサービスの project |
| `launch_id` | 文字列 | 必須 | UUID (版 1〜5)。起動ごとに新しく作る |
| `target_client_secret` | 文字列 | 必須 | 32 文字以上。呼ぶ側が乱数で作る |

応答 (201) は `targetProjectKey`、`launchId`、`clientId`、`adminUserIds` (管理者の ID の配列)、`issuedAt` (ISO 8601)、
`idempotent` (真偽)。秘密は返さない。

同じ `launch_id` と同じ秘密を送り直すと、何も変えずに `idempotent: true` で 201 を返す。応答を受け取れなかったときは、
同じ値で送り直す。同じ対象への発行は 1 つずつ進む。

| status | 条件 | 復旧 |
|---|---|---|
| 400 | Cernere に管理者がいない | 先に管理者を登録する |
| 403 | issuer がこの対象の発行を許されていない | 管理者が許可を足す |
| 404 | 対象の project が無いか、止まっている | `key` を確かめる |
| 409 | 同じ `launch_id` を別の秘密で使ったか、その発行が後の発行で替わっている | 新しい `launch_id` と秘密で起動し直す |

| 入力 | 期待結果 |
|---|---|
| 新しい `launch_id` | 201、`idempotent: false`。前の秘密でのログインは 401 になる |
| 同じ `launch_id` と秘密 | 201、`idempotent: true` |
| 同じ `launch_id` と別の秘密 | 409 |

## 利用者のログインの引き取り

利用者の画面が受け取った一回限りの code を、サーバーがトークンに替える。code は 60 秒で切れ、合わない交換でも消える。

実装: `native/src/app/service.cpp`、`native/src/app/auth_http.cpp`、`native/src/app/auth_code.cpp`

### auth.code.issue

ログイン中の利用者を、もう一度パスキーを求めずに別のサービスへ渡すための code を作る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/composite-session-code` |
| 認証と認可 | 利用者の access token と利用許可。対象は `client_id` の有効な project で、`target` の origin がその project の登録済みのログインの戻り先であること |
| 副作用 | あり。code か、同意の画面の券 (600 秒) を Redis に作る |
| 使う相手 | `browser` (Cernere の画面) |
| 回数の上限 | 利用者ごとに 60 秒に 10 回 |

| 要求 | 型 | 必須 | 値域 |
|---|---|---|---|
| `client_id` | 文字列 | 必須 | 渡す先の project |
| `target` | 文字列 | 必須 | 渡す先の URL |
| `code_challenge` | 文字列 | 必須 | S256 の PKCE。base64url で 43 文字 |
| `targetMode` | 文字列 | 任意 | `redirect`。それ以外は画面への postMessage として扱う |
| `state` | 文字列 | 任意 | 同意の後に画面へ返す値 |
| `code_audience` | 文字列 | 任意 | 付けるなら `service` だけ |

応答 (200) は `authCode:文字列`。

| status | `error` / `code` | 条件 | 復旧 |
|---|---|---|---|
| 401 | `no_session`、`invalid_session`、`user_not_found` | access token が無い、使えない、利用者がいない | ログインし直す |
| 401 | `Invalid Composite destination` | project が無い、または `target` が登録済みの戻り先でない | project の登録を直す |
| 403 | 利用許可の拒否 | [共通の決まり](#利用許可の拒否) | 同左 |
| 403 | `consent_required` | サービスの権限への同意が足りない。応答に `consentRequired` と `consentUrl` が付く | `consentUrl` を開いて同意を得る |
| 501 | 文言だけ | 対象が現地の本人確認を求めている | 現地の確認のあるログインを使う |

| 入力 | 期待結果 |
|---|---|
| 同意済みの利用者と、登録済みの `target` | 200、`authCode` |
| 同意していない利用者 | 403、`consent_required` と `consentUrl` |
| `code_challenge` が無い | 400 |

### auth.code.exchange

サービスのサーバーが code を、自分だけに向けた 15 分の project token に替える。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/exchange` |
| 認証と認可 | project token (`auth.project.login`) と、code を求めた画面が持つ PKCE の `code_verifier` |
| 副作用 | あり。code を使い切り、サービスのログインの記録 (900 秒) を作る |
| 使う相手 | `actio`、`aedilis`、`corpus`、`ostiarius`、`schedula`、`tendentia`、`tirocinium` |

要求は `code` (43 文字) と `code_verifier` (43〜128 文字) で、どちらも文字列、必須。

| 応答 (200) | 型 | 内容 |
|---|---|---|
| `user.id` | 文字列 | 連携していれば連携の番号 |
| `user.displayName`、`user.role` | 文字列 | 連携していれば主のアカウントのもの |
| `user.email` | null | 常に null |
| `projectToken` | 文字列 | PASETO v4.public。`aud` は project に登録した `hub_url`、期限は 900 秒 |

利用者の access token と refresh token は返さない。続けて使うには、
[`service.session.bind`](./service-authority.md#servicesessionbind) で自分のセッションに結び付ける。

| status | `error` / `code` | 条件 | 復旧 |
|---|---|---|---|
| 401 | `Invalid or expired auth code` | project token が使えない。code が無い、使用済み、別の project のもの。`code_verifier` が合わない。サービスへの同意が取り消されている | ログインを始めからやり直す |
| 401 | 文言だけ | 渡した後に、利用者のセッションか戻り先の登録が変わった | 同上 |
| 403 | `consent_required` | code を作った後に、同意が足りなくなった | ログインからやり直し、同意を得る |
| 403 | 利用許可の拒否 | [共通の決まり](#利用許可の拒否) | 同左 |
| 503 | 文言だけ | 署名の鍵が設定されていない | 運用者が鍵を入れる |

code は、後の確認で断られても使用済みになる。応答を受け取れなかったときも送り直さず、ログインからやり直す。

| 入力 | 期待結果 |
|---|---|
| 新しい code と正しい `code_verifier` | 200。`accessToken` と `refreshToken` は無い |
| 同じ code をもう一度 | 401 |
| 前の世代の project token | 401。code は残り、今の世代の token で交換できる |

### auth.code.exchange-self

Cernere 自身の画面が code を、利用者の access token と refresh token に替える。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/exchange/self` |
| 認証と認可 | `Origin` が Cernere の画面と同じで、code がその origin のために作られたこと。PKCE の `code_verifier` |
| 副作用 | あり。code を使い切り、30 日の refresh session を作る |
| 使う相手 | `browser` (Cernere の画面) |

要求は `auth.code.exchange` と同じ。応答 (200) は `accessToken` (15 分)、`refreshToken`、
`user` (`id`、`displayName`、`email` は常に null、`role`)。利用許可を待っている利用者にも返す。

code の誤り、`Origin` の違い、いなくなった利用者は、どれも `401 Invalid or expired auth code` になる。

| 入力 | 期待結果 |
|---|---|
| Cernere の画面からの正しい code | 200、二つのトークン |
| ほかの origin、または `Origin` が無い | 401。code は残る |
| サービス向けの code | 401 |

### auth.code.exchange-kiosk

会場の共有端末が code を、その利用者の 15 分の access token に替える。refresh token は渡さない。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/code/exchange` |
| 認証と認可 | project token。project に `auth-code:kiosk-exchange` の scope の宣言があり、code がその project の共有端末のために作られたこと |
| 副作用 | あり。code を使い切る |
| 使う相手 | `ostiarius` |

要求は `code:文字列` だけで、必須。応答 (200) は `userId` (アカウント自身の ID)、`accessToken`、`expiresIn` (900)。
`Pragma: no-cache` も付ける。

| status | 条件 | 復旧 |
|---|---|---|
| 401 | code が無効、使用済み、用途か project が違う。管理者の access token で呼んだ | ログインからやり直す |
| 403 | 利用許可の拒否 | [共通の決まり](#利用許可の拒否) |

| 入力 | 期待結果 |
|---|---|
| 宣言のある project の token と、共有端末向けの code | 200。`refreshToken` は無い |
| 宣言の無い project の token | 403 |
| 管理者の access token | 401 |

## 利用者のトークン

実装: `native/src/app/auth_http.cpp`、`native/src/app/user_session.cpp`

### auth.token.verify

サービスのサーバーが、受け取ったトークンが今も有効かを尋ねる。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/verify` |
| 認証と認可 | なし。トークン自身を本文で送る |
| 副作用 | なし |
| 使う相手 | `odeum` |
| 回数の上限 | 接続元ごとに 60 秒に 60 回 |

要求は `token:文字列`。応答はトークンが無効でも 200 で、次のどれかになる。

| 場合 | 応答 |
|---|---|
| project token が今の資格と合う | `valid: true`、`tokenType: "project"`、`project` (`key`、`name`、`clientId`) |
| 利用者の access token が有効 | `valid: true`、`tokenType: "user"`、`user` (`id` は連携の番号、`name`、`role`、`email` は常に null) |
| 無い、壊れている、期限切れ、失効済み、16 KiB を超える、ほかの種類 (PASETO や tool token) | `valid: false` だけ |

データベースと Redis の障害は `valid: false` にせず、500 で返す。

| 入力 | 期待結果 |
|---|---|
| 今の世代の project token | `valid: true`、`tokenType` は `project` |
| 止めた project の、期限内の token | `valid: false` |
| 同じ接続元から 60 秒に 61 回目 | 429 |

### auth.me.read

access token の持ち主の、アカウントの情報を読む。

| 項目 | 内容 |
|---|---|
| 口 | `GET /api/auth/me`、`POST /api/auth/me` (本文は読まない) |
| 認証と認可 | 利用者の access token |
| 副作用 | なし |
| 使う相手 | `browser` (Cernere の画面)、`ostiarius` |

| 応答 (200) | 型 | 内容 |
|---|---|---|
| `id` | 文字列 | アカウント自身の ID。連携の番号ではない |
| `name`、`role` | 文字列 | 表示名と、連携を含めた有効な役割 |
| `email` | null | 常に null |
| `hasGoogleAuth`、`hasGitHubAuth`、`hasDiscordAuth`、`hasPassword`、`hasPasskey` | 真偽 | 登録の有無 |
| `discordUsername` | 文字列か null | 連携した Discord の表示名 |
| `googleScopes` | 配列 | 許可済みの Google の範囲 |

`GET` は、データベースと Redis の障害 (500) を除くどの失敗も 401 で返す。

| 入力 | 期待結果 |
|---|---|
| 有効な access token | 200 |
| 失効した世代の access token | 401 |
| `Authorization` が無い | 401 |

### auth.session.refresh

refresh token を新しい組に替える。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/refresh` |
| 認証と認可 | 本文の refresh token |
| 副作用 | あり。古い refresh token を使用済みにし、30 日の新しいものを作る。使ってから 10 秒を過ぎた再提示では、その利用者の refresh session をすべて消す |
| 使う相手 | `browser` (Cernere の画面)、`tirocinium` (Node 版だけ) |

要求は `refreshToken:文字列`、必須。応答 (200) は `accessToken` (15 分) と `refreshToken`。

| status | 条件 | 復旧 |
|---|---|---|
| 401 | 知らない、または期限切れの refresh token | ログインし直す |
| 401 | 使ってから 10 秒を過ぎた refresh token の再提示。利用者の refresh session がすべて失効する | ログインし直す |
| 409 | `refresh_conflict`。同じ token の要求が重なった、または使ってから 10 秒以内の再提示。ほかの session は残る | 少し待ち、先に通った要求が保存した token を読み直す |
| 401 | 発行の後に、アカウントの失効か本人確認の設定の変更があった | ログインし直す |

応答を受け取れなくても、同じ refresh token を送り直さない。再提示として扱われる。

| 入力 | 期待結果 |
|---|---|
| 有効な refresh token | 200。新しい組 |
| 同じ refresh token を同時に 2 回 | 一つだけ 200。もう一つは 409 |
| 使ってから 10 秒以内の refresh token | 409。新しく受け取った方は使える |
| 使ってから 10 秒を過ぎた refresh token | 401。新しく受け取った方も使えなくなる |
| 期限切れの refresh token | 401 |

### auth.session.logout

refresh token を一つ消す。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/logout` |
| 認証と認可 | なし。refresh token を持つこと自体を根拠にする |
| 副作用 | あり。その refresh session を消す。access token は期限 (15 分) まで有効 |
| 使う相手 | `browser` (Cernere の画面) |

要求は `refreshToken:文字列`、任意。応答は、消すものが無くても 200 の `message: "Logged out"`。何度送ってもよい。

| 入力 | 期待結果 |
|---|---|
| 有効な refresh token | 200。その後の `auth.session.refresh` は 401 |
| 空の本文 | 200 |

## 公開の情報と死活

実装: `native/src/app/auth_http.cpp`、`native/src/app/http_routes.cpp`

### auth.public-keys.read

PASETO の署名を確かめるための公開鍵を配る。

| 項目 | 内容 |
|---|---|
| 口 | `GET /.well-known/cernere-public-key` |
| 認証と認可 | なし |
| 副作用 | なし |
| 使う相手 | `actio`、`aedilis`、`bibliotheca`、`calliope`、`corpus`、`discutere`、`praeforma`、`tirocinium`、`volputas` |

応答 (200) は `keys` の配列で、要素は `kid`、`alg` (`EdDSA`)、`public_key` (32 バイトの公開鍵の base64)、
`current` (今の署名に使う鍵か)。鍵を替えている間は、前の鍵も `current: false` で入る。鍵が無いサーバーでは空の配列になる。
`Cache-Control: public, max-age=600` を付ける。この時間より長く持つ相手は、知らない `kid` を見たときに取り直す。

| 入力 | 期待結果 |
|---|---|
| 鍵のあるサーバー | 200。`current: true` の鍵が一つ |
| 鍵の無いサーバー | 200、`keys: []` |

### auth.composite-origins.read

Cernere のログイン画面が、code の送り先が登録済みかを、送る前に確かめる。

| 項目 | 内容 |
|---|---|
| 口 | `GET /api/auth/composite/allowed-origins` |
| 認証と認可 | なし |
| 副作用 | なし |
| 使う相手 | `browser` (Cernere の画面) |

応答 (200) は `origins` (有効な project が登録した戻り先の origin の配列。project の `key` の順で、重複を除く) と、
`deviceProof` (この接続で、登録した端末の証明を使えるか)。最終の判定は、code を作る口と交換する口が行う。
一覧を作れないときは 503。

| 入力 | 期待結果 |
|---|---|
| 戻り先を登録した project がある | その origin が一度だけ入る |
| 戻り先の登録が一つでも形に合わない project | その project の origin は一つも入らない |

### auth.project-schemas.export

project の定義の一覧を渡す。利用者のデータは含まない。

| 項目 | 内容 |
|---|---|
| 口 | `GET /api/admin/projects/schema-export` |
| 認証と認可 | `project-schema:read` の scope を宣言した project の token か、管理者の access token |
| 副作用 | なし |
| 使う相手 | `foedus` ([公開の設定](../setup/public-exposure.md)による) |

要求は query の `key:文字列`、任意。省くと有効な project をすべて返す。`key` を書いたときは、止まっている project も返す。
応答 (200) は `projects` の配列で、要素は `key`、`name`、`description`、`schemaDefinition`。無い `key` は 404。

| 入力 | 期待結果 |
|---|---|
| 宣言のある project の token | 200 |
| 宣言の無い project の token | 403 |
| 無い `key` | 404 |

### auth.health.read

プロセスが答えられるかを確かめる。データベースと Redis の状態は含まない。

| 項目 | 内容 |
|---|---|
| 口 | `GET /health` |
| 認証と認可 | なし |
| 副作用 | なし |
| 使う相手 | `excubitor` |

応答 (200) は `status` (`ok`)、`service` (`cernere`)、`version`、`timestamp` (ISO 8601)。固有の拒否は無い。
データベースが止まっていても 200 を返す。

### auth.health.probe

サービスをまたいで同じ形の死活の応答。

| 項目 | 内容 |
|---|---|
| 口 | `GET /api/health` |
| 認証と認可 | なし。画面の中継では外へ出さない (404) |
| 副作用 | なし |
| 使う相手 | 公開リポに、呼ぶコードは見つからない (今の起動定義は `/health` を見る) |

応答 (200) は `ok` (`true`)、`service` (`cernere`)、`version`。固有の拒否は無い。

## 廃止した口

### auth.retired

パスワードでのログインと登録の口。呼ばれた理由が分かるように 410 で答える。

| 口 | `method` |
|---|---|
| `POST /api/auth/register` | `password` |
| `POST /api/auth/login` で `grant_type` が無いか、知らない値 | `password` |
| `POST /api/auth/composite/login`、`POST /api/auth/composite/register` | `password` |
| `POST /api/auth/composite/mfa-verify` | `mfa` |

認証は要らず、副作用も無い。応答 (410) は `error` (`login_method_retired`)、`method`、`message`。
送り直しても結果は変わらない。利用者のログインはパスキーに、サーバーは `auth.project.login` に替える。

| 入力 | 期待結果 |
|---|---|
| メールアドレスとパスワードでの `POST /api/auth/login` | 410 |
| `POST /api/auth/composite/` の、表に無い名前 | 404 |
