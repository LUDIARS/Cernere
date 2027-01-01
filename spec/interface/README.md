---
title: Cernere の API
type: interface
service: cernere
domain: authentication
status: implemented
---

# Cernere の API

C++ 版 (`native/`) が外へ開く口の一覧と、共通の決まりを置く。書き方は AIFormat の `FORMAT_API.md`、
チェーンの意味は AIFormat の `protocol/stateful-process-chain.md` に従う。

| 文書 | 内容 |
|---|---|
| [service-auth.md](service-auth.md) | サービスのトークンと、ログインの引き取り |
| [service-authority.md](service-authority.md) | サービスから見たログインの確認、一回限りの券、受け渡し |
| [service-link.md](service-link.md) | サービス間の接続。鍵の登録、相手の一覧、呼び出しの資格、同じ接続で頼む操作、利用者の代わりに呼ぶときの証明 |
| [service-connect.md](service-connect.md) | サービスの自動接続。管理者のログインだけで登録し、鍵を渡す |
| [workload.md](workload.md) | 拠点のプロセスどうしの短い token |
| [identity-data.md](identity-data.md) | 施設の名簿、パスキーの公開鍵、顔の同意 |
| [account-link.md](account-link.md)、[integrations.md](integrations.md) | 外部アカウントの連携、Discord と GitHub からの呼び出し |
| [passkey.md](passkey.md)、[mfa.md](mfa.md)、[device-session.md](device-session.md)、[onsite.md](onsite.md) | ログイン、回復、追加の確認、端末、会場 |
| [federation-consent.md](federation-consent.md) | アカウントの連携と、サービスの権限の確認 |
| [ws-user.md](ws-user.md)、[ws-user-account.md](ws-user-account.md)、[ws-user-admin.md](ws-user-admin.md) | 画面の WebSocket と、その操作 |
| [ws-project.md](ws-project.md) | サービスの WebSocket と、その操作 |
| [oidc.md](oidc.md) | OIDC と OAuth の口 |
| [admin-cli.md](admin-cli.md) | 運用のコマンド |

流れと背景は次の文書にある。口の形が本書と違うときは、本書と定義の文書を正とする。

| 文書 | 内容 |
|---|---|
| [auth-flows.md](auth-flows.md) | 認証の流れ |
| [ws-protocol.md](ws-protocol.md) | WebSocket のメッセージの型 |
| [peer-relay.md](peer-relay.md) | サービスどうしの直接の接続 |
| [oauth-token-storage.md](oauth-token-storage.md) | OAuth の token の保管 |
| [security_design.md](security_design.md)、[auth-schema-profile-boundaries.md](auth-schema-profile-boundaries.md) | 守りの考え方と、データの境界 |

## 名前の読み方

- 名前は `対象.動作`。二つの WebSocket には、`profile.get` や `enterprise.revoke_user` のように同じ `module.action` があり、
  中身が違う。`/ws/project` の側は `project-profile.get`、`enterprise-session.revoke-user` のように、名前の頭を変えて分けた。
- 名前は文書の中で使うもので、電文には「口」の文字列を送る。

## 共通の決まり

実装: `native/src/app/http_routes.cpp`、`auth_http.cpp`、`http_reply.cpp`、`http_upgrade.cpp`

### 待ち受けと上限

| 項目 | 上限 | 超えたとき |
|---|---|---|
| HTTP の見出し | 16 KiB | 431 |
| HTTP の本文 | 256 KiB | 413 |
| `/auth` の一通 | 1 MiB | close 1009 |
| `/ws/project` の一通 | 16 MiB | close 1009 |
| 一つの接続で処理を待つメッセージ | 64 件 | close 1008 |
| 送りきれずに溜まる応答 | 32 MiB | 切断 |
| 同時の接続 | 10000 本 (HTTP と WebSocket の合計) | 新しい接続を受けない |
| 相手から何も届かない WebSocket | 120 秒。サーバーは 30 秒ごとに `ping` を送る | 切断 |
| 外への HTTP の 1 回 | 10 秒 (定義に別の値があればそれ) | 口ごとの失敗 |

- 処理は 8 本のワーカーで進める。長く待つ処理は 1 本をふさぎ、8 本がふさがると、ほかの要求はどれかが終わるまで始まらない。
- workload の待受は別の決まりを持つ。[workload.md](workload.md#待受) を見る。サービス間の接続も同じで、[service-link.md](service-link.md#待受) を見る。
- 接続元は、設定で信頼した中継から来たときだけ `CF-Connecting-IP` を採る。`X-Forwarded-For` は使わない。

### 資格

| 資格 | 渡し方 | 有効な時間 |
|---|---|---|
| 利用者の access token | `Authorization: Bearer`、WebSocket では subprotocol | 15 分 |
| サービスの project token | 同じ | 60 分 |
| サービスの service token | 同じ | [auth.service-token.issue](service-auth.md#authservice-tokenissue) |
| 道具の token | 同じ | [auth.tool.login](service-auth.md#authtoollogin) |
| 操作の証明 | 口ごとに決めた見出しか項目 | 5 分、1 回だけ。[作り方](passkey.md#本人の操作の確認) |

### 失敗の形

HTTP は `{ "error": "<文>", "code"?: "<語>" }`。`code` は、画面が動きを変えるために要る所にだけ付く。
`/auth` と `/ws/project` は `{ type:"error", code, message, … }` で、詳しくは [ws-user.md](ws-user.md) と
[ws-project.md](ws-project.md) にある。OIDC の口は標準の形に従う。やり直してよいかを示す項目 (`error.retryable`) は、`/ws/project` だけにある。

## 共通の拒否

定義の「固有の拒否」には、この表と同じものを書かない。

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 400 | 項目ごとの文 | 本文の形、型、値域の誤り | 要求を直す |
| 401 | `Unauthorized` で始まる文など | 資格が無い、期限切れ、失効 | 取り直す。だめならログインし直す |
| 403 | 条件ごとの文 | 資格はあるが、権限か scope が足りない | 管理者に確かめる |
| 404 | `Unknown auth action: <名前>` など | 知らない口。設定で閉じている口も同じことがある | 名前と設定を確かめる |
| 413、431 | 接続の層の応答 | 本文か見出しの上限 | 小さくする |
| 429 | `Rate limit` を含む文 | 回数の上限 | 定義に書いた時間を待つ |
| 500 | `Internal server error` | DB、Redis、想定していない失敗。中身はサーバーのログにだけ残る | 時間を置く。書き込みは、結果を読み直してから決める |
| 503 | 口ごとの文 | 設定が揃っていない、頼る先が使えない | 運用者に確かめる |

本番では、500 台の応答の文はどれも `Internal server error` に置き換わる (口が自分で本文を作るときを除く)。

## チェーンに共通の値

一覧で `チェーン` とした口は、段の様子を返す形を持つ。運び方は AIFormat の `protocol/chain-carriage.md`、共通の部品は
[process-chain.md](../feature/process-chain.md) に従う。画面の操作は HTTPS で始め、続きを `/auth` の WebSocket か HTTPS で読む。
運用のコマンドは `--json` で同じ形を書く。一つの応答で最後まで待つ前からの口も残し、それぞれの違いは各定義の「切り替え」に書く。

相手の決まりで形を変えられない口は、外を待っても `単発` とした。OAuth の戻り、OIDC の標準の口、Discord と GitHub からの
呼び出しがこれに当たる。

## 一覧

全部で 303 件。このうちチェーンにするものは 14 件。使う相手の「見つからない」は、公開リポに呼ぶコードが無いこと、
「なし」は、廃止したか、まだ画面が無いことを示す。

### サーバーの資格とトークン

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`auth.project.login`](service-auth.md#authprojectlogin) | `POST /api/auth/login`、`grant_type` は `project_credentials` | 単発 | 1000 / - | なし | `actio`、`aedilis`、`bibliotheca`、`concordia`、`corpus`、`ostiarius`、`schedula`、`tendentia`、`tirocinium`、`volputas` |
| [`auth.tool.login`](service-auth.md#authtoollogin) | `POST /api/auth/login`、`grant_type` は `client_credentials` | 単発 | 1000 / - | あり | `cli` |
| [`auth.service-token.issue`](service-auth.md#authservice-tokenissue) | `POST /api/auth/service-token` | 単発 | 1000 / - | なし | `calliope`、`discutere`、`volputas` |
| [`auth.project-token.issue`](service-auth.md#authproject-tokenissue) | `POST /api/auth/project-token` | 単発 | 1000 / - | なし | `tirocinium` |
| [`auth.launch-credential.issue`](service-auth.md#authlaunch-credentialissue) | `POST /api/auth/project-launch-credential` | 単発 | 1000 / - | あり | `excubitor` |
| [`auth.code.issue`](service-auth.md#authcodeissue) | `POST /api/auth/composite-session-code` | 単発 | 1000 / - | あり | `browser` |
| [`auth.code.exchange`](service-auth.md#authcodeexchange) | `POST /api/auth/exchange` | 単発 | 1000 / - | あり | `actio`、`aedilis`、`corpus`、`ostiarius`、`schedula`、`tendentia`、`tirocinium` |
| [`auth.code.exchange-self`](service-auth.md#authcodeexchange-self) | `POST /api/auth/exchange/self` | 単発 | 1000 / - | あり | `browser` |
| [`auth.code.exchange-kiosk`](service-auth.md#authcodeexchange-kiosk) | `POST /api/auth/code/exchange` | 単発 | 1000 / - | あり | `ostiarius` |
| [`auth.token.verify`](service-auth.md#authtokenverify) | `POST /api/auth/verify` | 単発 | 1000 / - | なし | `odeum` |
| [`auth.me.read`](service-auth.md#authmeread) | `GET /api/auth/me`、`POST /api/auth/me` (本文は読まない) | 単発 | 1000 / - | なし | `browser`、`ostiarius` |
| [`auth.session.refresh`](service-auth.md#authsessionrefresh) | `POST /api/auth/refresh` | 単発 | 1000 / - | あり | `browser`、`tirocinium` |
| [`auth.session.logout`](service-auth.md#authsessionlogout) | `POST /api/auth/logout` | 単発 | 1000 / - | あり | `browser` |
| [`auth.public-keys.read`](service-auth.md#authpublic-keysread) | `GET /.well-known/cernere-public-key` | 単発 | 1000 / - | なし | `actio`、`aedilis`、`bibliotheca`、`calliope`、`corpus`、`discutere`、`praeforma`、`tirocinium`、`volputas` |
| [`service-connect.about`](service-connect.md#service-connectabout) | `GET /api/auth/service-connect/about` | 単発 | 1000 / - | なし | `concordia` |
| [`service-connect.redeem`](service-connect.md#service-connectredeem) | `POST /api/auth/service-connect/redeem` | 単発 | 1000 / - | あり | `concordia` |
| [`auth.composite-origins.read`](service-auth.md#authcomposite-originsread) | `GET /api/auth/composite/allowed-origins` | 単発 | 1000 / - | なし | `browser` |
| [`auth.project-schemas.export`](service-auth.md#authproject-schemasexport) | `GET /api/admin/projects/schema-export` | 単発 | 1000 / - | なし | `foedus` |
| [`auth.health.read`](service-auth.md#authhealthread) | `GET /health` | 単発 | 1000 / - | なし | `excubitor` |
| [`auth.health.probe`](service-auth.md#authhealthprobe) | `GET /api/health` | 単発 | 1000 / - | なし | 見つからない |
| [`auth.retired`](service-auth.md#authretired) | `POST /api/auth/register` など 4 つ (410) | 単発 | 1000 / - | なし | なし |
| [`service.session.bind`](service-authority.md#servicesessionbind) | `POST /api/auth/service/bind` | 単発 | 1000 / - | あり | `aedilis`、`corpus`、`ostiarius`、`tendentia` |
| [`service.session.check`](service-authority.md#servicesessioncheck) | `POST /api/auth/service/check` | 単発 | 1000 / - | なし | `aedilis`、`corpus`、`ostiarius`、`tendentia` |
| [`service.session.revoke`](service-authority.md#servicesessionrevoke) | `POST /api/auth/service/revoke` | 単発 | 1000 / - | あり | `aedilis`、`corpus`、`ostiarius`、`tendentia` |
| [`service.operation.authorize`](service-authority.md#serviceoperationauthorize) | `POST /api/auth/service/authorize` | 単発 | 1000 / - | あり | `aedilis`、`corpus`、`ostiarius`、`tendentia` |
| [`service.operation.consume`](service-authority.md#serviceoperationconsume) | `POST /api/auth/service/consume` | 単発 | 1000 / - | あり | `aedilis`、`corpus`、`ostiarius`、`tendentia` |
| [`service.delegation.issue`](service-authority.md#servicedelegationissue) | `POST /api/auth/service/delegate` | 単発 | 1000 / - | あり | `corpus` |
| [`service.delegation.consume`](service-authority.md#servicedelegationconsume) | `POST /api/auth/service/consume-delegation` | 単発 | 1000 / - | あり | `aedilis`、`bibliotheca`、`corpus`、`volputas` |
| [`service.upload.delegate`](service-authority.md#serviceuploaddelegate) | `POST /api/auth/service/delegate-upload` | 単発 | 1000 / - | あり | `corpus` |
| [`service.upload.begin`](service-authority.md#serviceuploadbegin) | `POST /api/auth/service/begin-upload` | 単発 | 1000 / - | あり | `corpus`、`volputas` |
| [`service.upload.finalize`](service-authority.md#serviceuploadfinalize) | `POST /api/auth/service/finalize-upload` | 単発 | 1000 / - | あり | `corpus`、`volputas` |
| [`service.upload.cancel`](service-authority.md#serviceuploadcancel) | `POST /api/auth/service/cancel-upload` | 単発 | 1000 / - | あり | `corpus`、`volputas` |
| [`service.identity.organizations`](service-authority.md#serviceidentityorganizations) | `POST /api/auth/service/identity-organizations` | 単発 | 1000 / - | あり | `corpus` |
| [`service.identity.face-consent-status`](service-authority.md#serviceidentityface-consent-status) | `POST /api/auth/service/identity-face-consent-status` | 単発 | 1000 / - | あり | `corpus` |
| [`service.identity.face-consent-create`](service-authority.md#serviceidentityface-consent-create) | `POST /api/auth/service/identity-face-consent-create` | 単発 | 1000 / - | あり | `corpus` |
| [`service.identity.face-consent-revoke`](service-authority.md#serviceidentityface-consent-revoke) | `POST /api/auth/service/identity-face-consent-revoke` | 単発 | 1000 / - | あり | `corpus` |
| [`workload.token.issue`](workload.md#workloadtokenissue) | TLS の待受の `POST /api/workload/token` | 単発 | 1000 / - | あり | `excubitor` |
| [`workload.token.introspect`](workload.md#workloadtokenintrospect) | TLS の待受の `POST /api/workload/introspect` | 単発 | 1000 / - | なし | `excubitor` |

### 本人確認の材料と連携

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`identity.roster.list`](identity-data.md#identityrosterlist) | `GET /api/identity/roster` | 単発 | 1000 / - | なし | `ostiarius` |
| [`identity.passkeys.export`](identity-data.md#identitypasskeysexport) | `GET /api/auth/passkey/export` | 単発 | 1000 / - | なし | `ostiarius` |
| [`identity.face-consent.policy`](identity-data.md#identityface-consentpolicy) | `GET /api/identity/face-consent/policy` | 単発 | 1000 / - | なし | 見つからない |
| [`identity.face-consent.status`](identity-data.md#identityface-consentstatus) | `GET /api/identity/face-consent/status` | 単発 | 1000 / - | あり | `browser` |
| [`identity.face-consent.create`](identity-data.md#identityface-consentcreate) | `POST /api/identity/face-consent` | 単発 | 1000 / - | あり | `ostiarius` |
| [`identity.face-consent.withdraw`](identity-data.md#identityface-consentwithdraw) | `DELETE /api/identity/face-consent` | 単発 | 1000 / - | あり | `browser` |
| [`identity.face-consent.revoke`](identity-data.md#identityface-consentrevoke) | `POST /api/identity/face-consent/revoke` | 単発 | 1000 / - | あり | `ostiarius` |
| [`identity.face-consent.list`](identity-data.md#identityface-consentlist) | `GET /api/identity/face-consents` | 単発 | 1000 / - | あり | `ostiarius` |
| [`identity.face-revocations.list`](identity-data.md#identityface-revocationslist) | `GET /api/identity/face-revocations` | 単発 | 1000 / - | あり | `ostiarius` |
| [`account.link.start`](account-link.md#accountlinkstart) | `POST /api/auth/link` | 単発 | 1000 / - | あり | `browser` |
| [`account.link.remove`](account-link.md#accountlinkremove) | `POST /api/auth/unlink` | 単発 | 1000 / - | あり | `browser` |
| [`account.link.callback`](account-link.md#accountlinkcallback) | `GET /auth/<provider>/callback` | 単発 | 1000 / - | あり | `browser` |
| [`account.login.retired`](account-link.md#accountloginretired) | `GET /auth/github/login`、`GET /auth/google/login` | 単発 | 1000 / - | なし | `actio`、`schedula` |
| [`vob.interaction`](integrations.md#vobinteraction) | `POST /api/discord/vob/interactions` | 単発 | 1000 / - | あり | `discord` |
| [`vob.shared-members`](integrations.md#vobshared-members) | `GET /api/vob/shared-members` | 単発 | 1000 / - | なし | GLab |
| [`glab.github-webhook`](integrations.md#glabgithub-webhook) | `POST /api/glab/github/webhook` | 単発 | 1000 / - | あり | `github` |

### ログインと本人の確認 (HTTP)

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`action.begin`](passkey.md#actionbegin) | `POST /api/auth/action/begin` | 単発 | 1000 / - | あり | `browser` |
| [`action.finish`](passkey.md#actionfinish) | `POST /api/auth/action/finish` | 単発 | 1000 / - | あり | `browser` |
| [`passkey.signup-begin`](passkey.md#passkeysignup-begin) | `POST /api/auth/passkey/signup-begin` | 単発 | 1000 / - | あり | `browser` |
| [`passkey.signup-finish`](passkey.md#passkeysignup-finish) | `POST /api/passkey-signup/finish`、`POST /api/auth/passkey/signup-finish` | チェーン | 1000 / 10000 | あり | `browser` |
| [`passkey.composite-signup-finish`](passkey.md#passkeycomposite-signup-finish) | `POST /api/auth/passkey/composite-signup-finish` | 単発 | 1000 / - | あり | 見つからない |
| [`passkey.login-begin`](passkey.md#passkeylogin-begin) | `POST /api/auth/passkey/login-begin` | 単発 | 1000 / - | あり | `cli` |
| [`passkey.login-finish`](passkey.md#passkeylogin-finish) | `POST /api/auth/passkey/login-finish` | 単発 | 1000 / - | あり | `cli` |
| [`passkey.composite-login-begin`](passkey.md#passkeycomposite-login-begin) | `POST /api/auth/passkey/composite-login-begin` | 単発 | 1000 / - | あり | `browser` |
| [`passkey.composite-login-finish`](passkey.md#passkeycomposite-login-finish) | `POST /api/auth/passkey/composite-login-finish` | 単発 | 1000 / - | あり | `browser` |
| [`passkey.device-proof-begin`](passkey.md#passkeydevice-proof-begin) | `POST /api/auth/passkey/device-proof-begin` | 単発 | 1000 / - | あり | `browser` |
| [`passkey.device-proof-finish`](passkey.md#passkeydevice-proof-finish) | `POST /api/auth/passkey/device-proof-finish` | 単発 | 1000 / - | あり | `browser` |
| [`passkey.register-begin`](passkey.md#passkeyregister-begin) | `POST /api/auth/passkey/register-begin` | 単発 | 1000 / - | あり | `browser` |
| [`passkey.register-finish`](passkey.md#passkeyregister-finish) | `POST /api/auth/passkey/register-finish` | 単発 | 1000 / - | あり | `browser` |
| [`passkey.list`](passkey.md#passkeylist) | `POST /api/auth/passkey/list` | 単発 | 1000 / - | なし | `browser` |
| [`passkey.delete`](passkey.md#passkeydelete) | `POST /api/auth/passkey/delete` | 単発 | 1000 / - | あり | `browser` |
| [`passkey.export-post`](passkey.md#passkeyexport-post) | `POST /api/auth/passkey/export` (501) | 単発 | 1000 / - | なし | なし |
| [`passkey.device-link`](passkey.md#passkeydevice-link) | `POST /api/auth/passkey/device-link` | 単発 | 1000 / - | あり | `browser` |
| [`passkey.device-register-begin`](passkey.md#passkeydevice-register-begin) | `POST /api/auth/passkey/device-register-begin` | 単発 | 1000 / - | あり | `browser` |
| [`passkey.device-register-finish`](passkey.md#passkeydevice-register-finish) | `POST /api/auth/passkey/device-register-finish` | 単発 | 1000 / - | あり | `browser` |
| [`passkey.device-pairing-status`](passkey.md#passkeydevice-pairing-status) | `POST /api/auth/passkey/device-pairing-status` | 単発 | 1000 / - | なし | `browser` |
| [`passkey.device-pairing-approve`](passkey.md#passkeydevice-pairing-approve) | `POST /api/auth/passkey/device-pairing-approve` | 単発 | 1000 / - | あり | `browser` |
| [`passkey.device-pairing-reject`](passkey.md#passkeydevice-pairing-reject) | `POST /api/auth/passkey/device-pairing-reject` | 単発 | 1000 / - | あり | `browser` |
| [`passkey.recovery-begin`](passkey.md#passkeyrecovery-begin) | `POST /api/auth/passkey/recovery-begin` | 単発 | 1000 / - | あり | `browser` |
| [`passkey.recovery-finish`](passkey.md#passkeyrecovery-finish) | `POST /api/auth/passkey/recovery-finish` | 単発 | 1000 / - | あり | `browser` |
| [`passkey.recovery-code-status`](passkey.md#passkeyrecovery-code-status) | `POST /api/auth/passkey/recovery-code-status` | 単発 | 1000 / - | なし | `browser` |
| [`passkey.recovery-code-issue`](passkey.md#passkeyrecovery-code-issue) | `POST /api/auth/passkey/recovery-code-issue` | 単発 | 1000 / - | あり | `browser` |
| [`passkey.recovery-code-begin`](passkey.md#passkeyrecovery-code-begin) | `POST /api/auth/passkey/recovery-code-begin` | 単発 | 1000 / - | あり | `browser` |
| [`passkey.recovery-code-finish`](passkey.md#passkeyrecovery-code-finish) | `POST /api/auth/passkey/recovery-code-finish` | 単発 | 1000 / - | あり | `browser` |
| [`passkey.recovery-confirm-begin`](passkey.md#passkeyrecovery-confirm-begin) | `POST /api/auth/passkey/recovery-confirm-begin` | 単発 | 1000 / - | あり | `browser` |
| [`passkey.recovery-confirm-finish`](passkey.md#passkeyrecovery-confirm-finish) | `POST /api/auth/passkey/recovery-confirm-finish` | 単発 | 1000 / - | あり | `browser` |
| [`passkey.recovery-request-cancel`](passkey.md#passkeyrecovery-request-cancel) | `POST /api/auth/passkey/recovery-request-cancel` | 単発 | 1000 / - | あり | `browser` |
| [`mfa.status`](mfa.md#mfastatus) | `GET /api/auth/mfa/status` | 単発 | 1000 / - | なし | `browser` |
| [`mfa.manage-begin`](mfa.md#mfamanage-begin) | `POST /api/auth/mfa/manage/begin` | 単発 | 1000 / - | あり | `browser` |
| [`mfa.manage-verify`](mfa.md#mfamanage-verify) | `POST /api/auth/mfa/manage/verify` | 単発 | 1000 / - | あり | `browser` |
| [`mfa.totp-setup`](mfa.md#mfatotp-setup) | `POST /api/auth/mfa/totp/setup` | 単発 | 1000 / - | あり | `browser` |
| [`mfa.totp-enable`](mfa.md#mfatotp-enable) | `POST /api/auth/mfa/totp/enable` | 単発 | 1000 / - | あり | `browser` |
| [`mfa.totp-disable`](mfa.md#mfatotp-disable) | `POST /api/auth/mfa/totp/disable` | 単発 | 1000 / - | あり | `browser` |
| [`mfa.onsite-start`](mfa.md#mfaonsite-start) | `POST /api/auth/mfa/onsite/start` | 単発 | 1000 / - | あり | 見つからない |
| [`mfa.verify`](mfa.md#mfaverify) | `POST /api/auth/mfa/verify` (410) | 単発 | 1000 / - | なし | なし |
| [`device.session`](device-session.md#devicesession) | `POST /api/auth/device/session` | 単発 | 1000 / - | あり | `browser` |
| [`device.logout`](device-session.md#devicelogout) | `POST /api/auth/device/logout` | 単発 | 1000 / - | あり | `browser` |
| [`device.list`](device-session.md#devicelist) | `POST /api/auth/device/list` | 単発 | 1000 / - | なし | 見つからない |
| [`device.revoke`](device-session.md#devicerevoke) | `POST /api/auth/device/revoke` (403) | 単発 | 1000 / - | なし | なし |
| [`device.revoke-all`](device-session.md#devicerevoke-all) | `POST /api/auth/device/revoke-all` (403) | 単発 | 1000 / - | なし | なし |
| [`composite-onsite.available`](onsite.md#composite-onsiteavailable) | `POST /api/auth/composite-onsite/available` | 単発 | 1000 / - | なし | `browser` |
| [`composite-onsite.begin`](onsite.md#composite-onsitebegin) | `POST /api/auth/composite-onsite/begin` | 単発 | 1000 / - | あり | `browser` |
| [`composite-onsite.finish`](onsite.md#composite-onsitefinish) | `POST /api/auth/composite-onsite/finish` | 単発 | 1000 / - | あり | `browser` |
| [`onsite-mfa.attest`](onsite.md#onsite-mfaattest) | `POST /api/mfa/onsite/attestations` | 単発 | 1000 / - | あり | `ostiarius` |
| [`venue-registration.attest`](onsite.md#venue-registrationattest) | `POST /api/auth/venue-registration/attestations` | 単発 | 1000 / - | あり | `ostiarius` |
| [`venue-registration.start`](onsite.md#venue-registrationstart) | `POST /api/auth/venue-registration/start` | 単発 | 1000 / - | あり | `browser` |
| [`venue-registration.status`](onsite.md#venue-registrationstatus) | `GET /api/auth/venue-registration/status` | 単発 | 1000 / - | なし | `browser` |
| [`onsite-kiosk.list`](onsite.md#onsite-kiosklist) | `GET /api/admin/onsite-kiosks` | 単発 | 1000 / - | なし | `browser` |
| [`onsite-kiosk.register`](onsite.md#onsite-kioskregister) | `POST /api/admin/onsite-kiosks` | 単発 | 1000 / - | あり | `browser` |
| [`onsite-kiosk.revoke`](onsite.md#onsite-kioskrevoke) | `POST /api/admin/onsite-kiosks/:lanId/revoke` | 単発 | 1000 / - | あり | `browser` |
| [`federation.request-create`](federation-consent.md#federationrequest-create) | `POST /api/federation/request-create` | 単発 | 1000 / - | あり | `browser` |
| [`federation.invite-create`](federation-consent.md#federationinvite-create) | `POST /api/federation/invite-create` | 単発 | 1000 / - | あり | `browser` |
| [`federation.invite-claim`](federation-consent.md#federationinvite-claim) | `POST /api/federation/invite-claim` | 単発 | 1000 / - | あり | `browser` |
| [`federation.request-claim`](federation-consent.md#federationrequest-claim) | `POST /api/federation/request-claim` | 単発 | 1000 / - | あり | `browser` |
| [`federation.request-status`](federation-consent.md#federationrequest-status) | `POST /api/federation/request-status` | 単発 | 1000 / - | なし | `browser` |
| [`federation.request-describe`](federation-consent.md#federationrequest-describe) | `POST /api/federation/request-describe` | 単発 | 1000 / - | なし | `browser` |
| [`federation.request-approve`](federation-consent.md#federationrequest-approve) | `POST /api/federation/request-approve` | 単発 | 1000 / - | あり | `browser` |
| [`federation.join-complete`](federation-consent.md#federationjoin-complete) | `POST /api/federation/join-complete` | 単発 | 1000 / - | あり | `browser` |
| [`federation.describe`](federation-consent.md#federationdescribe) | `POST /api/federation/describe` | 単発 | 1000 / - | なし | `browser` |
| [`federation.my-services`](federation-consent.md#federationmy-services) | `POST /api/federation/my-services` | 単発 | 1000 / - | なし | `browser` |
| [`federation.set-primary`](federation-consent.md#federationset-primary) | `POST /api/federation/set-primary` | 単発 | 1000 / - | あり | `browser` |
| [`federation.remove`](federation-consent.md#federationremove) | `POST /api/federation/remove` | 単発 | 1000 / - | あり | `browser` |
| [`consent-ticket.read`](federation-consent.md#consent-ticketread) | `GET /api/consent/ticket` | 単発 | 1000 / - | なし | `browser` |
| [`consent-ticket.decide`](federation-consent.md#consent-ticketdecide) | `POST /api/consent/decide` | 単発 | 1000 / - | あり | `browser` |

### 利用者の WebSocket `/auth`

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`session.connect`](ws-user.md#sessionconnect) | WebSocket `GET /auth` | - | - | あり | `browser` |
| [`session.ping`](ws-user.md#sessionping) | `/auth` の `ping` と `pong` | - | - | あり | `browser` |
| [`session.guest`](ws-user.md#sessionguest) | `/auth` の全部のメッセージ | - | - | なし | `browser` |
| [`relay.broadcast`](ws-user.md#relaybroadcast) | `/auth` の `relay` | 単発 | 1000 / - | なし | なし |
| [`relay.user`](ws-user.md#relayuser) | `/auth` の `relay` | 単発 | 1000 / - | なし | なし |
| [`relay.session`](ws-user.md#relaysession) | `/auth` の `relay` | 単発 | 1000 / - | なし | なし |
| [`profile.get`](ws-user-account.md#profileget) | `profile.get` | 単発 | 1000 / - | なし | `browser` |
| [`profile.set-display-name`](ws-user-account.md#profileset-display-name) | `profile.set_display_name` | 単発 | 1000 / - | あり | `browser` |
| [`profile.update`](ws-user-account.md#profileupdate) | `profile.update` | 単発 | 1000 / - | あり | `browser` |
| [`profile.update-privacy`](ws-user-account.md#profileupdate-privacy) | `profile.update_privacy` | 単発 | 1000 / - | あり | `browser` |
| [`profile.list-optouts`](ws-user-account.md#profilelist-optouts) | `profile.list_optouts` | 単発 | 1000 / - | なし | `browser` |
| [`profile.optout`](ws-user-account.md#profileoptout) | `profile.optout` | 単発 | 1000 / - | あり | `browser` |
| [`profile.remove-optout`](ws-user-account.md#profileremove-optout) | `profile.remove_optout` | 単発 | 1000 / - | あり | `browser` |
| [`user.get`](ws-user-account.md#userget) | `user.get` | 単発 | 1000 / - | なし | なし |
| [`user.search`](ws-user-account.md#usersearch) | `user.search` | 単発 | 1000 / - | なし | `browser` |
| [`user.get-profile`](ws-user-account.md#userget-profile) | `user.get_profile` | 単発 | 1000 / - | なし | `browser` |
| [`user.test-account-deletion`](ws-user-account.md#usertest-account-deletion) | `user.test_account_deletion` | 単発 | 1000 / - | なし | `browser` |
| [`user.delete-account`](ws-user-account.md#userdelete-account) | `user.delete_account` | 単発 | 1000 / - | あり | `browser` |
| [`security-event.list`](ws-user-account.md#security-eventlist) | `security_event.list` | 単発 | 1000 / - | なし | `browser` |
| [`user-access.status`](ws-user-account.md#user-accessstatus) | `user_access.status` | 単発 | 1000 / - | なし | `browser` |
| [`user-access.apply`](ws-user-account.md#user-accessapply) | `user_access.apply` | 単発 | 1000 / - | あり | `browser` |
| [`user-access.withdraw`](ws-user-account.md#user-accesswithdraw) | `user_access.withdraw` | 単発 | 1000 / - | あり | `browser` |
| [`user-access.list`](ws-user-account.md#user-accesslist) | `user_access.list` | 単発 | 1000 / - | なし | `browser` |
| [`user-access.decide`](ws-user-account.md#user-accessdecide) | `user_access.decide` | 単発 | 1000 / - | あり | `browser` |
| [`login-alert.list`](ws-user-account.md#login-alertlist) | `login_alert.list` | 単発 | 1000 / - | なし | `browser` |
| [`login-alert.start`](ws-user-account.md#login-alertstart) | `POST /api/login-alert/start`、`login_alert.start` | チェーン | 1000 / 90000 | あり | `browser` |
| [`login-alert.verify`](ws-user-account.md#login-alertverify) | `login_alert.verify` | 単発 | 1000 / - | あり | `browser` |
| [`login-alert.remove`](ws-user-account.md#login-alertremove) | `login_alert.remove` | 単発 | 1000 / - | あり | `browser` |
| [`device-session.list`](ws-user-account.md#device-sessionlist) | `device_session.list` | 単発 | 1000 / - | なし | `browser` |
| [`device-session.revoke`](ws-user-account.md#device-sessionrevoke) | `device_session.revoke` | 単発 | 1000 / - | あり | `browser` |
| [`device-session.revoke-all`](ws-user-account.md#device-sessionrevoke-all) | `device_session.revoke_all` | 単発 | 1000 / - | あり | `browser` |
| [`signup-fields.for-return`](ws-user-account.md#signup-fieldsfor-return) | `signup_fields.for_return` | 単発 | 1000 / - | なし | `browser` |
| [`signup-fields.save`](ws-user-account.md#signup-fieldssave) | `signup_fields.save` | 単発 | 1000 / - | あり | `browser` |
| [`consent.list`](ws-user-account.md#consentlist) | `consent.list` | 単発 | 1000 / - | なし | `list` は `browser`、`get` はなし |
| [`consent.get`](ws-user-account.md#consentget) | `consent.get` | 単発 | 1000 / - | なし | `list` は `browser`、`get` はなし |
| [`consent.decide`](ws-user-account.md#consentdecide) | `consent.decide` | 単発 | 1000 / - | あり | `browser` |
| [`consent.revoke`](ws-user-account.md#consentrevoke) | `consent.revoke` | 単発 | 1000 / - | あり | `browser` |
| [`managed-project.my-data`](ws-user-account.md#managed-projectmy-data) | `managed_project.my_data` | 単発 | 1000 / - | なし | `browser` |
| [`managed-project.my-data-all`](ws-user-account.md#managed-projectmy-data-all) | `managed_project.my_data_all` | 単発 | 1000 / - | なし | `browser` |
| [`managed-project.overview`](ws-user-account.md#managed-projectoverview) | `managed_project.overview` | 単発 | 1000 / - | なし | `browser` |
| [`managed-project.open-url`](ws-user-account.md#managed-projectopen-url) | `managed_project.open_url` | 単発 | 1000 / - | なし | `browser` |
| [`managed-project.list-optouts`](ws-user-account.md#managed-projectlist-optouts) | `managed_project.list_optouts` | 単発 | 1000 / - | なし | `browser` |
| [`managed-project.optout`](ws-user-account.md#managed-projectoptout) | `managed_project.optout` | 単発 | 1000 / - | あり | `browser` |
| [`managed-project.remove-optout`](ws-user-account.md#managed-projectremove-optout) | `managed_project.remove_optout` | 単発 | 1000 / - | あり | `browser` |
| [`mcp-grant.list`](ws-user-account.md#mcp-grantlist) | `mcp_grant.list` | 単発 | 1000 / - | なし | なし |
| [`mcp-grant.revoke`](ws-user-account.md#mcp-grantrevoke) | `mcp_grant.revoke` | 単発 | 1000 / - | あり | なし |
| [`mcp-device.register`](ws-user-account.md#mcp-deviceregister) | `mcp_device.register` | 単発 | 1000 / - | あり | 見つからない |
| [`mcp-device.revoke`](ws-user-account.md#mcp-devicerevoke) | `mcp_device.revoke` | 単発 | 1000 / - | あり | なし |
| [`mcp-device.list`](ws-user-account.md#mcp-devicelist) | `mcp_device.list` | 単発 | 1000 / - | なし | なし |
| [`organization.list`](ws-user-admin.md#organizationlist) | `organization.list` | 単発 | 1000 / - | なし | `browser` |
| [`organization.get`](ws-user-admin.md#organizationget) | `organization.get` | 単発 | 1000 / - | なし | なし |
| [`organization.presence`](ws-user-admin.md#organizationpresence) | `organization.presence` | 単発 | 1000 / - | なし | `browser` |
| [`organization.create`](ws-user-admin.md#organizationcreate) | `organization.create` | 単発 | 1000 / - | あり | `browser` |
| [`organization.update`](ws-user-admin.md#organizationupdate) | `organization.update` | 単発 | 1000 / - | あり | なし |
| [`organization.delete`](ws-user-admin.md#organizationdelete) | `organization.delete` | 単発 | 1000 / - | あり | なし |
| [`member.list`](ws-user-admin.md#memberlist) | `member.list` | 単発 | 1000 / - | なし | `browser` |
| [`member.add`](ws-user-admin.md#memberadd) | `member.add` | 単発 | 1000 / - | あり | `browser` |
| [`member.update-role`](ws-user-admin.md#memberupdate-role) | `member.update_role` | 単発 | 1000 / - | あり | `browser` |
| [`member.remove`](ws-user-admin.md#memberremove) | `member.remove` | 単発 | 1000 / - | あり | `browser` |
| [`project-definition.list`](ws-user-admin.md#project-definitionlist) | `project_definition.list` | 単発 | 1000 / - | なし | なし |
| [`project-definition.get`](ws-user-admin.md#project-definitionget) | `project_definition.get` | 単発 | 1000 / - | なし | なし |
| [`project-definition.create`](ws-user-admin.md#project-definitioncreate) | `project_definition.create` | 単発 | 1000 / - | あり | なし |
| [`project-definition.update`](ws-user-admin.md#project-definitionupdate) | `project_definition.update` | 単発 | 1000 / - | あり | なし |
| [`project-definition.delete`](ws-user-admin.md#project-definitiondelete) | `project_definition.delete` | 単発 | 1000 / - | あり | なし |
| [`org-project.list`](ws-user-admin.md#org-projectlist) | `org_project.list` | 単発 | 1000 / - | なし | なし |
| [`org-project.enable`](ws-user-admin.md#org-projectenable) | `org_project.enable` | 単発 | 1000 / - | あり | なし |
| [`org-project.disable`](ws-user-admin.md#org-projectdisable) | `org_project.disable` | 単発 | 1000 / - | あり | なし |
| [`managed-project.list`](ws-user-admin.md#managed-projectlist) | `managed_project.list` | 単発 | 1000 / - | なし | `browser` |
| [`managed-project.get`](ws-user-admin.md#managed-projectget) | `managed_project.get` | 単発 | 1000 / - | なし | `browser` |
| [`managed-project.connections`](ws-user-admin.md#managed-projectconnections) | `managed_project.connections` | 単発 | 1000 / - | なし | なし |
| [`managed-project.templates`](ws-user-admin.md#managed-projecttemplates) | `managed_project.templates` | 単発 | 1000 / - | なし | `browser` |
| [`managed-project.get-template`](ws-user-admin.md#managed-projectget-template) | `managed_project.get_template` | 単発 | 1000 / - | なし | `browser` |
| [`managed-project.register`](ws-user-admin.md#managed-projectregister) | `managed_project.register` | 単発 | 1000 / - | あり | `browser` |
| [`managed-project.update-schema`](ws-user-admin.md#managed-projectupdate-schema) | `managed_project.update_schema` | 単発 | 1000 / - | あり | `browser` |
| [`managed-project.delete`](ws-user-admin.md#managed-projectdelete) | `managed_project.delete` | 単発 | 1000 / - | あり | `browser` |
| [`managed-project.rotate-secret`](ws-user-admin.md#managed-projectrotate-secret) | `managed_project.rotate_secret` | 単発 | 1000 / - | あり | `browser` |
| [`managed-project.definition-history`](ws-user-admin.md#managed-projectdefinition-history) | `managed_project.definition_history` | 単発 | 1000 / - | なし | なし |
| [`service-connect.describe`](service-connect.md#画面の操作) | `service_connect.describe` | 単発 | 1000 / - | なし | `browser` |
| [`service-connect.link`](service-connect.md#画面の操作) | `service_connect.link` | 単発 | 1000 / - | あり | `browser` |
| [`service-connect.relink`](service-connect.md#画面の操作) | `service_connect.relink` | 単発 | 1000 / - | あり | `browser` |
| [`service-connect.login`](service-connect.md#画面の操作) | `service_connect.login` | 単発 | 1000 / - | あり | `browser` |
| [`account-recovery.issue`](ws-user-admin.md#account-recoveryissue) | `account_recovery.issue` | 単発 | 1000 / - | あり | `browser` |
| [`account-recovery.revoke`](ws-user-admin.md#account-recoveryrevoke) | `account_recovery.revoke` | 単発 | 1000 / - | あり | `browser` |
| [`account-recovery.freeze`](ws-user-admin.md#account-recoveryfreeze) | `account_recovery.freeze` | 単発 | 1000 / - | あり | なし |
| [`enterprise.list`](ws-user-admin.md#enterpriselist) | `enterprise.list` | 単発 | 1000 / - | なし | `browser` |
| [`enterprise.save-connection`](ws-user-admin.md#enterprisesave-connection) | `enterprise.save_connection` | 単発 | 1000 / - | あり | `browser` |
| [`enterprise.save-identity`](ws-user-admin.md#enterprisesave-identity) | `enterprise.save_identity` | 単発 | 1000 / - | あり | `browser` |
| [`enterprise.accept-suggestion`](ws-user-admin.md#enterpriseaccept-suggestion) | `enterprise.accept_suggestion` | 単発 | 1000 / - | あり | `browser` |
| [`enterprise.revoke-user`](ws-user-admin.md#enterpriserevoke-user) | `enterprise.revoke_user` | 単発 | 1000 / - | あり | `browser` |
| [`oidc-client.list`](ws-user-admin.md#oidc-clientlist) | `oidc_client.list` | 単発 | 1000 / - | なし | `browser` |
| [`oidc-client.register`](ws-user-admin.md#oidc-clientregister) | `oidc_client.register` | 単発 | 1000 / - | あり | `browser` |
| [`oidc-client.rotate-secret`](ws-user-admin.md#oidc-clientrotate-secret) | `oidc_client.rotate_secret` | 単発 | 1000 / - | あり | `browser` |
| [`oidc-client.update-redirect-uris`](ws-user-admin.md#oidc-clientupdate-redirect-uris) | `oidc_client.update_redirect_uris` | 単発 | 1000 / - | あり | `browser` |
| [`oidc-client.enable`](ws-user-admin.md#oidc-clientenable) | `oidc_client.enable` | 単発 | 1000 / - | あり | `browser` |
| [`oidc-client.disable`](ws-user-admin.md#oidc-clientdisable) | `oidc_client.disable` | 単発 | 1000 / - | あり | `browser` |
| [`oidc-client.update-consent`](ws-user-admin.md#oidc-clientupdate-consent) | `oidc_client.update_consent` | 単発 | 1000 / - | あり | なし |
| [`oidc-keys.status`](ws-user-admin.md#oidc-keysstatus) | `oidc_keys.status` | 単発 | 1000 / - | なし | `browser` |
| [`mcp-connector.create`](ws-user-admin.md#mcp-connectorcreate) | `mcp_connector.create` | 単発 | 1000 / - | あり | なし |
| [`mcp-connector.list`](ws-user-admin.md#mcp-connectorlist) | `mcp_connector.list` | 単発 | 1000 / - | なし | なし |
| [`mcp-connector.update-permissions`](ws-user-admin.md#mcp-connectorupdate-permissions) | `mcp_connector.update_permissions` | 単発 | 1000 / - | あり | なし |
| [`mcp-connector.set-active`](ws-user-admin.md#mcp-connectorset-active) | `mcp_connector.set_active` | 単発 | 1000 / - | あり | なし |
| [`discord-bot.get`](ws-user-admin.md#discord-botget) | `discord_bot.get` | 単発 | 1000 / - | なし | `browser` |
| [`discord-bot.update`](ws-user-admin.md#discord-botupdate) | `discord_bot.update` | 単発 | 1000 / - | あり | `browser` |
| [`discord-bot.register-commands`](ws-user-admin.md#discord-botregister-commands) | `POST /api/discord-bot/register-commands`、`discord_bot.register_commands` | チェーン | 1000 / 45000 | あり | `browser` |
| [`workload-authority.register`](ws-user-admin.md#workload-authorityregister) | `workload_authority.register` | 単発 | 1000 / - | あり | `browser` |
| [`workload-authority.grant`](ws-user-admin.md#workload-authoritygrant) | `workload_authority.grant` | 単発 | 1000 / - | あり | `browser` |
| [`workload-authority.revoke-principal`](ws-user-admin.md#workload-authorityrevoke-principal) | `workload_authority.revoke_principal` | 単発 | 1000 / - | あり | `browser` |
| [`workload-authority.revoke-key`](ws-user-admin.md#workload-authorityrevoke-key) | `workload_authority.revoke_key` | 単発 | 1000 / - | あり | `browser` |
| [`workload-authority.revoke-grant`](ws-user-admin.md#workload-authorityrevoke-grant) | `workload_authority.revoke_grant` | 単発 | 1000 / - | あり | `browser` |
| [`workload-authority.revoke-token`](ws-user-admin.md#workload-authorityrevoke-token) | `workload_authority.revoke_token` | 単発 | 1000 / - | あり | `browser` |
| [`glab-membership.list`](ws-user-admin.md#glab-membershiplist) | `glab_membership.list` | 単発 | 1000 / - | なし | `browser` |
| [`glab-membership.join`](ws-user-admin.md#glab-membershipjoin) | `POST /api/glab-membership/join`、`glab_membership.join` | チェーン | 1000 / 120000 | あり | `browser` |
| [`glab-membership.graduate`](ws-user-admin.md#glab-membershipgraduate) | `POST /api/glab-membership/graduate`、`glab_membership.graduate` | チェーン | 1000 / 120000 | あり | `browser` |
| [`glab-membership.restore-student`](ws-user-admin.md#glab-membershiprestore-student) | `POST /api/glab-membership/restore-student`、`glab_membership.restore_student` | チェーン | 1000 / 120000 | あり | `browser` |
| [`glab-membership.sync`](ws-user-admin.md#glab-membershipsync) | `POST /api/glab-membership/sync`、`glab_membership.sync` | チェーン | 1000 / 120000 | あり | `browser` |
| [`glab-membership.reconcile`](ws-user-admin.md#glab-membershipreconcile) | `POST /api/glab-membership/reconcile`、`glab_membership.reconcile` | チェーン | 1000 / 600000 | なし | `browser` |
| [`glab-membership.apply-org-settings`](ws-user-admin.md#glab-membershipapply-org-settings) | `POST /api/glab-membership/apply-org-settings`、`glab_membership.apply_org_settings` | チェーン | 1000 / 30000 | あり | `browser` |

### サービス用の WebSocket `/ws/project`

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`project-ws.connect`](ws-project.md#project-wsconnect) | WebSocket `GET /ws/project` | - | - | あり | `actio`、`aedilis`、`concordia`、`ostiarius`、`schedula`、`tirocinium`、`volputas` |
| [`project-ws.ping`](ws-project.md#project-wsping) | `/ws/project` の `ping` | - | - | なし | サービス全部 |
| [`project-ws.request`](ws-project.md#project-wsrequest) | `/ws/project` の `module_request` | 単発 | 1000 / - | 操作による | サービス全部 |
| [`user-data.get`](ws-project.md#user-dataget) | `managed_project.get_user_data` | 単発 | 1000 / - | なし | `actio`、`aedilis`、`ostiarius`、`schedula`、`volputas` |
| [`user-data.set`](ws-project.md#user-dataset) | `managed_project.set_user_data` | 単発 | 1000 / - | あり | `actio`、`aedilis`、`schedula`、`volputas` |
| [`user-data.delete`](ws-project.md#user-datadelete) | `managed_project.delete_user_data` | 単発 | 1000 / - | あり | `actio`、`schedula` |
| [`user-data.list`](ws-project.md#user-datalist) | `managed_project.list_user_data` | 単発 | 1000 / - | なし | `volputas` |
| [`registration.list`](ws-project.md#registrationlist) | `managed_project.list_registrations` | 単発 | 1000 / - | なし | 見つからない |
| [`project-profile.get`](ws-project.md#project-profileget) | `profile.get` | 単発 | 1000 / - | なし | `actio`、`aedilis`、`ostiarius`、`schedula` |
| [`project-profile.update`](ws-project.md#project-profileupdate) | `profile.update` | 単発 | 1000 / - | あり | `actio`、`schedula` |
| [`identity-claim.get`](ws-project.md#identity-claimget) | `managed_project.get_identity_claims` | 単発 | 1000 / - | なし | `aedilis` |
| [`identity-claim.resolve-user`](ws-project.md#identity-claimresolve-user) | `managed_project.resolve_user_by_claim` | 単発 | 1000 / - | なし | `actio` |
| [`user-permission.get`](ws-project.md#user-permissionget) | `managed_project.get_user_permissions` | 単発 | 1000 / - | なし | 見つからない |
| [`project-schema.update`](ws-project.md#project-schemaupdate) | `managed_project.update_schema` | 単発 | 1000 / - | あり | `actio`、`schedula` |
| [`oauth-token.store`](ws-project.md#oauth-tokenstore) | `managed_project.store_oauth_token` | 単発 | 1000 / - | あり | `actio`、`aedilis`、`schedula` |
| [`oauth-token.get`](ws-project.md#oauth-tokenget) | `managed_project.get_oauth_token` | 単発 | 1000 / - | なし | `actio`、`aedilis`、`schedula` |
| [`oauth-token.list`](ws-project.md#oauth-tokenlist) | `managed_project.list_oauth_tokens` | 単発 | 1000 / - | なし | `actio`、`schedula` |
| [`oauth-token.delete`](ws-project.md#oauth-tokendelete) | `managed_project.delete_oauth_token` | 単発 | 1000 / - | あり | `actio`、`schedula` |
| [`peer.register-endpoint`](ws-project.md#peerregister-endpoint) | `managed_relay.register_endpoint` | 単発 | 1000 / - | あり | `actio`、`schedula` |
| [`peer.unregister-endpoint`](ws-project.md#peerunregister-endpoint) | `managed_relay.unregister_endpoint` | 単発 | 1000 / - | あり | `actio`、`schedula` |
| [`peer.request`](ws-project.md#peerrequest) | `managed_relay.request_peer` | 単発 | 1000 / - | あり | `packages/service-adapter` |
| [`peer.verify-challenge`](ws-project.md#peerverify-challenge) | `managed_relay.verify_challenge` | 単発 | 1000 / - | あり | `packages/service-adapter` |
| [`project-token.verify`](ws-project.md#project-tokenverify) | `managed_project.verify_token` | 単発 | 1000 / - | なし | `packages/service-adapter` |
| [`voluptas-survey.list-statuses`](ws-project.md#voluptas-surveylist-statuses) | `voluptas_survey.list_response_statuses` | 単発 | 1000 / - | なし | `volputas` |
| [`voluptas-survey.get`](ws-project.md#voluptas-surveyget) | `voluptas_survey.get_response` | 単発 | 1000 / - | なし | `volputas` |
| [`voluptas-survey.save`](ws-project.md#voluptas-surveysave) | `voluptas_survey.save_response` | 単発 | 1000 / - | あり | `volputas` |
| [`enterprise-session.login`](ws-project.md#enterprise-sessionlogin) | `enterprise.login` | 単発 | 1000 / - | あり | `concordia` |
| [`enterprise-session.verify`](ws-project.md#enterprise-sessionverify) | `enterprise.verify` | 単発 | 1000 / - | なし | `concordia` |
| [`enterprise-session.refresh`](ws-project.md#enterprise-sessionrefresh) | `enterprise.refresh` | 単発 | 1000 / - | あり | `packages/service-adapter` |
| [`enterprise-session.logout`](ws-project.md#enterprise-sessionlogout) | `enterprise.logout` | 単発 | 1000 / - | あり | `concordia` |
| [`enterprise-session.revoke-user`](ws-project.md#enterprise-sessionrevoke-user) | `enterprise.revoke_user` | 単発 | 1000 / - | あり | `packages/service-adapter` |
| [`operator-session.login`](service-connect.md#operator-sessionlogin) | `operator.login` | 単発 | 1000 / - | あり | `concordia` |
| [`operator-session.verify`](service-connect.md#operator-sessionverify) | `operator.verify` | 単発 | 1000 / - | なし | `concordia` |
| [`operator-session.logout`](service-connect.md#operator-sessionlogout) | `operator.logout` | 単発 | 1000 / - | あり | なし |
| [`project-passkey.begin-login`](ws-project.md#project-passkeybegin-login) | `auth.passkey-login-begin` | 単発 | 1000 / - | あり | `tirocinium` |
| [`project-passkey.finish-login`](ws-project.md#project-passkeyfinish-login) | `auth.passkey-login-finish` | 単発 | 1000 / - | あり | `tirocinium` |
| [`project-auth.retired`](ws-project.md#project-authretired) | `/ws/project` の `auth.login` など 6 つ | 単発 | 1000 / - | なし | `schedula` |

### OIDC と OAuth

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`oidc.discovery`](oidc.md#oidcdiscovery) | `GET /.well-known/openid-configuration` | 単発 | 1000 / - | なし | Cloudflare Access など、外の OIDC の client |
| [`oidc.authorization-server-metadata`](oidc.md#oidcauthorization-server-metadata) | `GET /.well-known/oauth-authorization-server` | 単発 | 1000 / - | なし | MCP クライアント |
| [`oidc.jwks`](oidc.md#oidcjwks) | `GET /.well-known/jwks.json` | 単発 | 1000 / - | なし | Cloudflare Access など、外の OIDC の client |
| [`oidc.authorize`](oidc.md#oidcauthorize) | `GET /oidc/authorize` | 単発 | 1000 / - | あり | `volputas`、Cloudflare Access、MCP クライアント |
| [`oidc.token`](oidc.md#oidctoken) | `POST /oidc/token` | 単発 | 1000 / - | あり | `volputas`、Cloudflare Access、MCP クライアント |
| [`oidc.userinfo`](oidc.md#oidcuserinfo) | `GET /oidc/userinfo` | 単発 | 1000 / - | なし | `volputas`、Cloudflare Access |
| [`oidc.register`](oidc.md#oidcregister) | `POST /oidc/register` | 単発 | 1000 / - | あり | MCP クライアント |
| [`oidc.refresh-challenge`](oidc.md#oidcrefresh-challenge) | `POST /oidc/mcp/refresh/challenge` | 単発 | 1000 / - | あり | MCP クライアント |
| [`oidc.revoke`](oidc.md#oidcrevoke) | `POST /oidc/revoke` | 単発 | 1000 / - | あり | MCP クライアント |
| [`oidc.introspect`](oidc.md#oidcintrospect) | `POST /oidc/introspect` | 単発 | 1000 / - | なし | `corpus` |
| [`oidc.consent-request`](oidc.md#oidcconsent-request) | `GET /api/auth/oidc/request` | 単発 | 1000 / - | なし | `browser` |
| [`oidc.approve`](oidc.md#oidcapprove) | `POST /api/auth/oidc/approve` | 単発 | 1000 / - | あり | `browser` |
| [`oidc.deny`](oidc.md#oidcdeny) | `POST /api/auth/oidc/deny` | 単発 | 1000 / - | あり | `browser` |

### コマンド

| 名前 | 口 | 答え方 | `waitMs` / `timeoutMs` | 副作用 | 使う相手 |
|---|---|---|---|---|---|
| [`admin.admin-role.grant`](admin-cli.md#adminadmin-rolegrant) | `cernere-admin grant-admin` | 単発 | 1000 / - | あり | `cli` |
| [`admin.data-sharing.grant`](admin-cli.md#admindata-sharinggrant) | `cernere-admin grant-data-sharing` | 単発 | 1000 / - | あり | `cli` |
| [`admin.oidc-client.register`](admin-cli.md#adminoidc-clientregister) | `cernere-admin register-oidc-client` | 単発 | 1000 / - | あり | `cli` |
| [`admin.service-key.register`](admin-cli.md#adminservice-keyregister) | `cernere-admin register-service-key` | 単発 | 1000 / - | あり | `cli` |
| [`admin.service-key.revoke`](admin-cli.md#adminservice-keyrevoke) | `cernere-admin revoke-service-key` | 単発 | 1000 / - | あり | `cli` |
| [`admin.service-link.allow`](admin-cli.md#adminservice-linkallow) | `cernere-admin allow-service-link` | 単発 | 1000 / - | あり | `cli` |
| [`admin.service-link.list`](admin-cli.md#adminservice-linklist) | `cernere-admin list-service-links` | 単発 | 1000 / - | なし | `cli` |
| [`admin.project.register`](admin-cli.md#adminprojectregister) | `cernere-admin register-project` | チェーン | 1000 / 120000 | あり | `cli` |
| [`admin.project-secret.rotate`](admin-cli.md#adminproject-secretrotate) | `cernere-admin rotate-project-secret` | チェーン | 1000 / 120000 | あり | `cli` |
| [`admin.site-data.export`](admin-cli.md#adminsite-dataexport) | `cernere-admin export-data` | チェーン | 1000 / 900000 | あり | `cli` |
| [`admin.site-data.import`](admin-cli.md#adminsite-dataimport) | `cernere-admin import-data` | チェーン | 1000 / 900000 | あり | `cli` |
| [`database.migrate`](admin-cli.md#databasemigrate) | `cernere-migrate` | チェーン | 1000 / 3600000 | あり | `cli` |
| [`server.run`](admin-cli.md#serverrun) | `cernere-server` | 常駐 | - | あり | `cli` |
| [`server.check`](admin-cli.md#servercheck) | `cernere-server --check` | 単発 | 1000 / - | なし | `cli` |
