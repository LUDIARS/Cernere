---
title: パスキーと、本人の操作の確認の API
type: interface
service: cernere
domain: authentication
status: implemented
---

# パスキーと、本人の操作の確認の API

利用者のログイン、アカウントの作成、パスキーの追加と削除、回復、大事な操作の前の本人確認に使う口を定める。
流れの説明は [認証フロー一覧](auth-flows.md#パスキー-入口の統合-2026-10-14)、設計の理由は
[パスキーのみの認証](../plan/2026-10-14-passkey-only-authentication.md) にある。

## 共通の決まり

実装: `native/src/app/passkey.cpp`、`native/src/core/webauthn.cpp`

- 特に書かない限り、答え方は `単発`、`waitMs` は 1000、使う相手は `browser` とする。どの応答にも `Cache-Control: no-store` が付く。
- どの口でも起こる拒否は [README の「共通の拒否」](README.md#共通の拒否)にまとめ、ここには固有のものだけを書く。
- 拒否の本文は `{ error, code? }`。`code` は、下の表に書いたものだけに付く。status が 500 以上のときは、本番では `error` が
  決まった一文になる。
- begin は `options` を返し、finish はブラウザーが作った `response` を受け取る。どちらも WebAuthn の JSON の形で、
  利用者の確認 (生体認証か端末の PIN) を必須とする。`options.timeout` は 60000。
- begin で作った記録は 300 秒で消え、finish で 1 回だけ使える。finish が失敗しても使い切りなので、begin からやり直す。
  `passkey.register-finish` だけは、検証が済むまで記録を残す。
- 登録の `response` は、応答の種類が `none` か、自分で署名した `packed` のものを受け付ける。`response.transports` を付けるなら
  文字列の配列にする。

### サービスへのログインの項目

「サービスへ渡す」口 (composite と device-proof) は、begin と finish に同じ値を送る。違えば拒否する。

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `code_challenge` | 文字列 | 必須 | S256 の値 (43 文字) |
| `target` | 文字列 | サービス向けは必須 | 対象の project が登録した origin の URL。2048 バイトまで |
| `client_id` | 文字列 | サービス向けは必須 | 512 バイトまで |
| `targetMode` | 文字列 | 任意 | `post_message` (既定) か `redirect` |
| `state` | 文字列 | 任意 | 512 バイトまで。`passkey.device-proof-*` では必須で、32 文字以上 |
| `code_audience` | 文字列 | 任意 | `service` だけ |
| `devicePublicKey` | 文字列 | 任意 | P-256 の公開鍵。端末を登録するときだけ、`passkey.composite-login-*` に付ける |

`target` を省くと Cernere 自身の画面のログインになる。そのときは要求の `Origin` が Cernere の画面でなければならず、
`client_id`、`devicePublicKey`、`code_audience` を付けられない。

| status | `error` か `code` | 条件 | 復旧 |
|---|---|---|---|
| 401 | `Invalid Composite destination` | project が無い、止まっている、送り先が未登録、`Origin` が合わない | 登録を確かめる |
| 403 | `Passkey ceremony origin does not match the destination` | `Origin` が送り先とも Cernere とも違う | 正しい画面から始める |
| 501 | 本番では決まった一文 | 対象のサービスが会場での確認を求めている | [`composite-onsite.begin`](onsite.md#composite-onsitebegin) を使う |

成功すると `authCode` を返す。60 秒で消え、1 回だけ使える。交換は
[トークン交換](auth-flows.md#共通-トークン交換-exchange)に従う。

## 本人の操作の確認

実装: `native/src/app/passkey.cpp`

大事な操作の前にパスキーで確かめ、1 回だけ使える証明を受け取る。証明は `X-Cernere-Action-Proof` に入れて送る。
証明は、利用者、送った時の access token (または `sessionId`)、`action`、`resource` に結び付く。
証明を取った後に access token を取り直すと使えない。

HTTP の口で使う組は次のとおり。WebSocket の操作で使う組は、[一覧](README.md)から各操作の定義を見る。

| `action` | `resource` | 使う口 |
|---|---|---|
| `passkey.register` | 自分の利用者 ID | `passkey.register-begin` (パスキーが 1 つ以上あるとき) |
| `passkey.delete` | パスキーの `id` | `passkey.delete` |
| `passkey.pairing_approve` | `approvalResource` | `passkey.device-pairing-approve` |
| `recovery_code.issue` | 自分の利用者 ID | `passkey.recovery-code-issue` (初回を除く) |
| `recovery_request.cancel` | `requestId` | `passkey.recovery-request-cancel` |
| `mfa.manage` | 自分の利用者 ID | [`mfa.manage-begin`](mfa.md#mfamanage-begin) |
| `federation.approve`、`federation.join` | `requestId` | [連携の承認と参加](federation-consent.md#端末の追加と参加) |
| `federation.set_primary` | 連携の ID | [`federation.set-primary`](federation-consent.md#federationset-primary) |
| `federation.remove` | `<連携の ID>:<外す利用者 ID>` | [`federation.remove`](federation-consent.md#federationremove) |
| `oauth.link`、`oauth.unlink` | `github`、`google`、`discord` | 外部アカウントの連携と解除 |

証明を使う口に共通の拒否は、403 の `Action authentication required` (付いていない、長さが 32〜512 でない)、
`Action proof is missing, expired, or already used`、`Action proof does not match this operation` の 3 つ。どれも、証明を取り直す。

### action.begin

本人確認を始める。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/action/begin` |
| 認証と認可 | 利用者の Bearer |
| 副作用 | あり。確認の記録を 300 秒置く |
| 回数の上限 | 利用者ごとに 300 秒で 30 回 |

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `action` | 文字列 | 必須 | 決まった操作の名前だけ |
| `resource` | 文字列 | 必須 | 前後の空白を除いて 1〜512 文字 |
| `sessionId` | UUID | 任意 | WebSocket の操作に使うときの、接続のセッション ID |

成功は `{ ceremonyId, options }`。`options.allowCredentials` に自分のパスキーが入る。

固有の拒否: 403 `A passkey must be registered before this action can be authorized`。先にパスキーを登録する。

### action.finish

本人確認を終え、証明を受け取る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/action/finish` |
| 認証と認可 | `action.begin` と同じ利用者の Bearer |
| 副作用 | あり。パスキーの使用の記録を進め、証明を 300 秒置く |

要求は `ceremonyId` (UUID) と `response` の 2 つだけ。成功は `{ proof, expiresIn: 300 }`。

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 403 | `Action authentication challenge expired or already used` | 記録が無い | begin からやり直す |
| 403 | `Action authentication does not belong to this session` | 別の利用者が始めた | 同じ利用者で始める |
| 403 | `Passkey does not belong to this user`、`Passkey verification failed` | 自分のパスキーでない、署名が合わない | begin からやり直す |
| 401 | `Passkey authorization changed; authenticate again` | 確認の間にパスキーが変わった | begin からやり直す |

| 入力・状況 | 期待結果 |
|---|---|
| 決まっていない `action` で始める | 400 |
| パスキーの無い利用者が始める | 403 |
| 同じ `ceremonyId` で 2 回終える | 2 回目は 403 |

## アカウントの作成

実装: `native/src/app/passkey.cpp`、`native/src/app/vob.cpp`、`native/src/app/federation_http.cpp`

### passkey.signup-begin

この端末に新しいパスキーを作り、アカウントを作る準備をする。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/passkey/signup-begin` |
| 認証と認可 | 不要 |
| 副作用 | あり。登録の記録を 300 秒置く。アカウントはまだ作らない |
| 回数の上限 | 600 秒で、接続元ごとに 5 回、近い接続元の範囲ごとに 300 回、全体で 3000 回。会場の確認が済んでいれば、接続元の代わりに確認 1 件ごとに 5 回 |

要求は空の `{}` か、[会場の確認](onsite.md#会場での新規登録)が済んだ人の `{ venueChallengeId:UUID }`。名前やメールなど、ほかの項目があれば 400。確認が済んでいない番号は
422 `venue_challenge_invalid`。成功は `{ signupId, options }`。

### passkey.signup-finish

アカウントとパスキーを作り、そのままログインさせる。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/passkey/signup-finish`。`vobToken` を付ける登録は、`POST /api/passkey-signup/finish` の[チェーン](#チェーンの形)でも受ける |
| 認証と認可 | 不要。`signupId` が鍵になる |
| 副作用 | あり。利用者、パスキー、30 日の refresh の記録を、一つの transaction で作る |
| `waitMs` / `timeoutMs` | 1000 / 10000 (チェーンの表) |

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `signupId` | UUID | 必須 | begin の値 |
| `response` | 登録の応答 | 必須 | |
| `venueChallengeId` | UUID | 任意 | [会場の確認](onsite.md#会場での新規登録)が済んだもの |
| `vobToken` | 文字列 | 任意 | V.O.B の登録リンクの値。20〜200 文字の英数字と `_`、`-` |
| `federation` | `{ requestId, deviceSecret }` | 任意 | [承認された端末の追加](federation-consent.md#端末の追加と参加) |

下の 3 つは、どれか一つだけを付けられる。成功は 201。

| 項目 | 型 | 内容 |
|---|---|---|
| `user.id`、`user.role` | 文字列 | 利用者 ID と、今の役割 |
| `user.displayName` | 文字列か null | 連携で作ったときだけ、主の名前が入る |
| `user.email` | null | 常に null |
| `user.needsProfile`、`user.federated` | 真偽 | 名前を入れる必要があるか、連携で作ったか |
| `user.registrationOrigin` | 文字列か null | `venue`、`outside_venue`、`discord_vob`。連携なら null |
| `accessToken`、`refreshToken` | 文字列 | |

`outside_venue` と、V.O.B で参加から日が浅い人は、管理者の許可待ちになる。

| status | `error` か `code` | 条件 | 復旧 |
|---|---|---|---|
| 400 | `Challenge expired or missing - please retry` | `signupId` の記録が無い | begin からやり直す |
| 400 | `Passkey registration failed verification` | `response` が合わない | begin からやり直す |
| 422 | `venue_challenge_invalid` | 会場の確認が無い、期限切れ、使用済み | 会場の確認をやり直す |
| 422 | `vob_token_invalid` | リンクが無効、サーバーに居ない、連携済み、Discord を確かめられない | Discord でリンクを取り直す |
| 404、403 | `Sign-in transfer not found`、`This sign-in transfer belongs to another account` | 端末の追加の値が違う | 端末の追加をやり直す |
| 409 | `This sign-in transfer is not approved yet` | まだ承認されていない | 承認を待つ |
| 409 | `This sign-in transfer was already used`、`Sign-in transfer approval changed; start again` | 使用済み、承認した人の状態が変わった | 端末の追加をやり直す |
| 409 | `federation_join_refused`、`federation_revision_conflict` | 連携に入れない、連携が変わった | 端末の追加をやり直す |
| 410 | `federation_join_expired` | 端末の追加の期限切れ | 端末の追加をやり直す |

応答を受け取れなかったときは、アカウントが出来ていることがある。新しく作り直す前に、作ったパスキーでログインを試す。

#### チェーンの形

`vobToken` があるときだけ、Discord の返事を待つ。そのため `POST /api/passkey-signup/finish` で始めるチェーンを持つ。
要求は `signupId`、`response`、`vobToken` の 3 つで、どれも必須。`vobToken` の無い登録はデータベースの処理だけで終わるので、
`signup-finish` を使う。

- まだログインしていないので、利用者の代わりに `X-Cernere-Chain-Key` で始めた画面を見分ける
  ([ログイン前の操作](../feature/process-chain.md#ログイン前の操作))。
- `durable` は `status-only`。答えに資格情報が入るので、記録には値を残さない。`retainMs` は 60000、`cancel` は `none`。
  同時に進める数は `signupId` につき 1。
- 根の `data` は、`signup-finish` の成功の本文と同じ。
- 受け付ける前の拒否: 400 (項目の誤り、`Challenge expired or missing - please retry` は `signupId` の記録が無い)、
  429 (`signupId` ごとに 300 秒で 5 回、接続元ごとに 600 秒で 300 回)。

```text
passkey-signup
├─ link-check                        登録リンクを確かめる
├─ membership   after link-check     サーバーに居ることを確かめる
└─ account      after membership     アカウントを作り、ログインさせる
```

| 単位 | `after` | 必須 | 結果 | 失敗の理由 | 実行する所 | 目安の時間 |
|---|---|---|---|---|---|---|
| `link-check` | - | 必須 | なし (無効かどうかだけ) | `link-invalid` (再試行不可)、`database-failed` (再試行可) | 自分 | 上限 1 秒 |
| `membership` | `link-check` | 必須 | なし (外の人の情報を渡さない) | `not-member` (再試行不可)、`membership-unknown` (再試行可) | Discord のメンバーの照会 | 2 秒で打ち切る |
| `account` | `membership` | 必須 | なし。トークンは根の `data` に入れる | `ceremony-expired`、`registration-invalid`、`link-used` (再試行不可)、`storage-unavailable`、`database-failed` (再試行可) | 自分 | 上限 3 秒 |

- 深さは 2、単位は 4。`account` は一つの transaction なので、失敗したときの `effect` は `none` になる。
- 管理者への知らせは待たないので、単位に入れない。

| 入力・状況 | 期待結果 |
|---|---|
| チェーンに `vobToken` を付けない | 400。`signupId` は残る |
| Discord の返事に 3 秒かかる | 1 秒で `pending`。`membership` は `running`。残りは後から届く |
| Discord の返事が、打ち切るまでに無い | `membership` は `membership-unknown` で失敗、`account` は `skipped`。アカウントは出来ない |
| 答えを受け取る前にサーバーが再起動した | 読み直すと、終わっていれば 410 `CHAIN_GONE`、途中なら `interrupted`。画面は、先にログインを試すように案内する |
| `venueChallengeId` と `vobToken` を両方付ける | 400。`signupId` は残る |

| 切り替え | 内容 |
|---|---|
| 今の口 | 終わるまで答えない。Discord の待ちは最長 5 秒で、過ぎれば 422 |
| 今の相手 | `frontend/src/lib/passkey-account-api.ts`、`frontend/src/lib/federation-api.ts` |
| 変わること | 1 秒で途中の様子が分かる。居ないことと、確かめられないことを分けて返せる |
| 並べて動かす間 | 画面を替えるまで今の口を残す |

### passkey.composite-signup-finish

アカウントを作り、サービスへ渡す `authCode` を返す。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/passkey/composite-signup-finish` |
| 認証と認可 | 不要。`Origin` が Cernere の画面であること |
| 副作用 | `passkey.signup-finish` と同じ。refresh の記録は作らず、`authCode` を作る |
| 使う相手 | 公開リポに呼ぶ所は無い |
| `waitMs` / `timeoutMs` | 1000 / 10000 |

要求は `passkey.signup-finish` の項目 (`federation` を除く) に、サービスへのログインの項目を足したもの。
成功は 201 で `{ authCode }`。呼ぶ所が見つからないので、チェーンは持たない。呼ぶ画面を作るときに、`passkey-signup` と同じ形で足す。
サービスの権限の確認が要るときは、アカウントは出来た上で 403 の `consent_required` を返す
([`passkey.composite-login-finish`](#passkeycomposite-login-finish) と同じ)。

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 403 | `Origin is not allowed` | Cernere の画面からでない | Cernere の画面で作る |
| 409 | `Account creation completed, but sign-in completion failed. …` | アカウントは出来たが、許可待ちなどで `authCode` を出せない | 作り直さず、ログイン画面で新しいパスキーを使う |

| 入力・状況 | 期待結果 |
|---|---|
| `federation` を付ける | 400。端末の追加は Cernere の画面で終える |
| 許可待ちになるアカウントを、サービス向けに作る | アカウントは出来て、409 |

## ログイン

実装: `native/src/app/passkey.cpp`、`native/src/app/device.cpp`

### passkey.login-begin

Cernere へのログインを始める。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/passkey/login-begin` |
| 認証と認可 | 不要 |
| 副作用 | あり。ログインの記録を 300 秒置く |
| 使う相手 | `cli` (`native/tests/live_http_tests.cpp`)。今の画面は `passkey.composite-login-begin` を使う |
| 回数の上限 | 接続元ごとに 900 秒で 300 回 (`passkey.composite-login-begin` と合わせて数える) |

要求は `{}`。サービスへのログインの項目を付けると 400。成功は `{ options, challengeOwner }`。

### passkey.login-finish

Cernere へのログインを終え、トークンを受け取る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/passkey/login-finish` |
| 認証と認可 | 不要。パスキーの署名を確かめる |
| 副作用 | あり。refresh の記録か端末の資格を作り、ログインの出来事を記録する |
| 使う相手 | `cli` (`native/tests/live_http_tests.cpp`) |

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `challengeOwner` | 文字列 | 必須 | begin の値 |
| `response` | 認証の応答 | 必須 | |
| `deviceSession` | 真偽 | 任意 | `true` で、端末の Cookie のログインにする。機能が無効なら無視する |

成功は `{ user: { id, login, displayName, email, role, avatarUrl }, accessToken, refreshToken }`。`email` は常に null。
端末の Cookie のときは `refreshToken` が空になり、`deviceSession: true` と `Set-Cookie` が付く。続きは
[端末のセッション](device-session.md)に従う。

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 401 | `Unauthorized: passkey not registered`、`Unauthorized: passkey signature failed` | 知らないパスキー、署名が合わない | begin からやり直す |
| 401 | `Passkey authorization changed; authenticate again` | 確認の間にパスキーが変わった | begin からやり直す |
| 500 | 本番では決まった一文 | begin の記録が無い、`response` の中身が begin と合わない | begin からやり直す |

500 の行は利用者の側の失敗だが、今のコードは内部の失敗と同じ status で返す。

### passkey.composite-login-begin

サービスか、Cernere 自身の画面へのログインを始める。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/passkey/composite-login-begin` |
| 認証と認可 | 不要。`Origin` を送り先と照合する |
| 副作用 | あり。送り先を結び付けた記録を 300 秒置く |
| 回数の上限 | `passkey.login-begin` と同じ枠 |

要求は[サービスへのログインの項目](#サービスへのログインの項目)。成功は `{ options, challengeOwner }`。

`devicePublicKey` を付けたときの固有の拒否は、403 の `Registered device access is unavailable` と `Client IP is unavailable`
(端末の登録を使えない配備)、`Origin is not allowed` の 3 つ。端末の登録をやめてログインする。

### passkey.composite-login-finish

ログインを終え、`authCode` を受け取る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/passkey/composite-login-finish` |
| 認証と認可 | 不要。パスキーの署名と、サービスを使う許可を確かめる |
| 副作用 | あり。`authCode` を 60 秒置く。`devicePublicKey` があれば、端末を 30 日登録する |

要求は begin と同じ項目に `challengeOwner` と `response` を足す。成功は `{ authCode, deviceId? }`。`deviceId` は端末を
登録したときだけ入る。

拒否は `passkey.login-finish` の表に、次を足す。

| status | `code` | 条件 | 復旧 |
|---|---|---|---|
| 403 | `consent_required` | サービスの権限の確認が要る。本文に `consentRequired: true` と `consentUrl` が入る | `consentUrl` を開く ([権限の確認](federation-consent.md#サービスの権限の確認)) |
| 403 | `approval_required` | 管理者の許可待ち | 許可を待つ |
| 403 | `account_locked` | アカウントが止められている | 管理者に連絡する |
| 403 | `federation_founder_detached` | 自分の番号が、抜けた連携で使われている | 連携に戻るか、連携を閉じる |

| 入力・状況 | 期待結果 |
|---|---|
| begin と違う `state` で終える | 500。`challengeOwner` は使い切り |
| Cernere 自身の画面へのログインを、許可待ちの人が終える | `authCode` が返る |
| サービスへのログインを、許可待ちの人が終える | 403 `approval_required` |

### passkey.device-proof-begin

登録した端末で、パスキーを使わずにサービスへログインする。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/passkey/device-proof-begin` |
| 認証と認可 | 不要。`Origin` が Cernere の画面、接続元が登録した時と同じであること |
| 副作用 | あり。確認の値を 60 秒置く |
| 回数の上限 | 接続元ごとに 60 秒で 120 回 (finish と合わせて数える) |

要求はサービスへのログインの項目 (`devicePublicKey` を除く) に `deviceId` を足したもの。成功は `{ challenge }`。

### passkey.device-proof-finish

端末の鍵で署名し、`authCode` を受け取る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/passkey/device-proof-finish` |
| 認証と認可 | 端末の鍵の署名。begin と同じ接続元であること |
| 副作用 | あり。`authCode` を 60 秒置く |

要求は begin の項目に `challenge` と、`challenge` への `signature` (P-256、86 文字) を足したもの。成功は `{ authCode }`。
begin と finish の固有の拒否は次のとおり。`consent_required` などは `passkey.composite-login-finish` と同じ。

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 401 | `Device verification failed` | 端末が無い、失効、期限切れ、接続元か送り先が違う、署名が合わない。どれかは示さない | パスキーでログインし直す |
| 403 | `Registered device access is unavailable`、`Client IP is unavailable` | この配備では使えない | パスキーでログインする |

| 入力・状況 | 期待結果 |
|---|---|
| 同じ `challenge` で 2 回終える | 2 回目は 401 |
| 元のパスキーを消した後に終える | 401 |

## パスキーの管理

実装: `native/src/app/passkey.cpp`

### passkey.register-begin

ログイン中の利用者に、この端末のパスキーを足す準備をする。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/passkey/register-begin` |
| 認証と認可 | 利用者の Bearer。パスキーが 1 つ以上あれば `passkey.register` の証明 |
| 副作用 | あり。登録の記録を 300 秒置く。前の記録は上書きする |

要求は `{}`。成功は `options` そのもの (包まない)。`excludeCredentials` に今のパスキーが入る。

### passkey.register-finish

パスキーを足す。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/passkey/register-finish` |
| 認証と認可 | 利用者の Bearer |
| 副作用 | あり。パスキーを保存し、本人へ知らせる出来事を記録する |

要求は `response` と、任意の `nickname` (64 文字まで。超えた分は切る)。成功は 201 で
`{ ok: true, credentialId, nickname, deviceType, backedUp }`。`deviceType` は `singleDevice` か `multiDevice`。

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 400 | `Passkey registration failed verification` | `response` が合わない | もう一度パスキーを作る。記録は残っている |
| 500 | 本番では決まった一文 | begin の記録が無い、登録済みのパスキー | begin からやり直す |

### passkey.list

自分のパスキーの一覧を読む。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/passkey/list` |
| 認証と認可 | 利用者の Bearer。自分の分だけ |
| 副作用 | なし |

要求は `{}`。成功は `{ items: [...] }` で、新しい順。各行は `id`、`credentialId`、`nickname` (null あり)、`deviceType`、
`backedUp`、`aaguid` (null あり)、`createdAt`、`lastUsedAt` (null あり)。

### passkey.delete

自分のパスキーを一つ消す。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/passkey/delete` |
| 認証と認可 | 利用者の Bearer と `passkey.delete` の証明 |
| 副作用 | あり。パスキーと、それで作った端末の資格を失効させ、本人へ知らせる |

要求は `id` (一覧の `id`)。成功は `{ ok: true, removed: 1 }`。

固有の拒否: 404 `Passkey not found`、409 `The final passkey cannot be deleted` (最後の 1 つは消せない)。

| 入力・状況 | 期待結果 |
|---|---|
| パスキーが 1 つの利用者が消す | 409。パスキーは残る |
| 別のパスキーの ID で取った証明を使う | 403。証明は使い切り |

### passkey.export-post

`POST /api/auth/passkey/export` は使えない。常に 501 を返し、副作用は無い。使う相手も無い。
公開鍵の一覧は `GET /api/auth/passkey/export` で読む。

## 別の端末の追加

実装: `native/src/app/pairing.cpp`

元の端末が QR を出し、追加する端末がパスキーを作る。元の端末が 4 桁の番号を入れて承認するまで、パスキーは使えない。
同じアカウントにパスキーを足す仕組みで、別のアカウントをまとめる[連携](federation-consent.md)とは違う。

| 名前 | 口 | 認証と認可 | 副作用 |
|---|---|---|---|
| [`passkey.device-link`](#passkeydevice-link) | `POST /api/auth/passkey/device-link` | 利用者の Bearer。証明は求めない | あり。180 秒の追加の記録を作り、まだ読まれていない前の記録を無効にする |
| [`passkey.device-register-begin`](#passkeydevice-register-begin) | `POST /api/auth/passkey/device-register-begin` | 不要。`token` が鍵になる | あり。`token` を使い切り、登録の記録を 300 秒置く |
| [`passkey.device-register-finish`](#passkeydevice-register-finish) | `POST /api/auth/passkey/device-register-finish` | 不要。`ceremonyId` が鍵になる | あり。承認待ちのパスキーを保存し、本人へ知らせる。ログインはさせない |
| [`passkey.device-pairing-status`](#passkeydevice-pairing-status) | `POST /api/auth/passkey/device-pairing-status` | 利用者の Bearer。自分が作った追加だけ | なし |
| [`passkey.device-pairing-approve`](#passkeydevice-pairing-approve) | `POST /api/auth/passkey/device-pairing-approve` | 利用者の Bearer と `passkey.pairing_approve` の証明 | あり。待っていたパスキーを使えるようにし、本人へ知らせる |
| [`passkey.device-pairing-reject`](#passkeydevice-pairing-reject) | `POST /api/auth/passkey/device-pairing-reject` | 利用者の Bearer。自分が作った追加だけ | あり。待っているパスキーと追加の記録を無効にする |

### passkey.device-link

元の端末で QR の中身を作る。
回数の上限: 利用者ごとに 600 秒で 10 回。

要求は `{}`。成功は `{ pairingId, url, expiresIn: 180 }`。`url` の `#t=` の後が、1 回だけ使える値になる。

### passkey.device-register-begin

追加する端末が QR を読み、登録を始める。
回数の上限: 接続元ごとに 600 秒で 60 回。

要求は `token`。成功は `{ ceremonyId, options, account: { label } }`。`label` は追加先の表示名。

固有の拒否: 401 `Pairing link is invalid or expired`。QR を出し直す。

### passkey.device-register-finish

追加する端末がパスキーを作り、承認を待つ。

要求は `ceremonyId`、`response`、任意の `nickname` (64 文字まで)。成功は 202 で
`{ pending: true, pairingId, matchCode }`。`matchCode` は 4 桁で、この端末にだけ出す。

固有の拒否: 401 `Pairing expired; scan a new QR code`、400 `Passkey registration failed verification`。どちらも QR から始める。

### passkey.device-pairing-status

元の端末が、追加の進み具合を見る。
使う相手: `browser` (3 秒ごと)。

要求は `pairingId`。成功は `{ pairingId, state, candidateLabel?, approvalResource? }`。

| `state` | 意味 |
|---|---|
| `waiting` | QR が読まれるのを、または登録が終わるのを待っている |
| `candidate` | 承認を待っている。`candidateLabel` と `approvalResource` が入る |
| `approved`、`rejected`、`expired` | 終わった。`expired` には、QR を出し直して無効になったものを含む |

固有の拒否: 404 `Pairing not found`。

### passkey.device-pairing-approve

元の端末で番号を入れ、追加を承認する。

要求は `pairingId` と `matchCode` (4 桁)。成功は `{ approved: true }`。番号が違っても証明は使い切るので、毎回取り直す。

| status | `error` か `code` | 条件 | 復旧 |
|---|---|---|---|
| 400 | `pairing_match_mismatch` | 番号が違う (2 回目まで) | 番号を確かめ、証明を取り直す |
| 409 | `pairing_match_locked` | 3 回目の番号違い。追加は無効になる | QR から始める |
| 409 | `No device is waiting for approval` | まだ登録が終わっていない | 状態を見直す |
| 409 | `This device can no longer be approved; start again` | 登録から 600 秒を過ぎた、断った、全端末のログアウトがあった | QR から始める |

### passkey.device-pairing-reject

追加を断る。

要求は `pairingId`。成功は `{ rejected: true }`。無い ID や、承認が済んだものでも同じ応答を返し、何も変えない。

| 入力・状況 (別の端末の追加) | 期待結果 |
|---|---|
| 同じ QR を 2 台で読む | 後の方は 401 |
| 違う番号を 3 回入れる | 400、400、409。3 回目で追加は無効 |
| 承認の後で断る | `{ rejected: true }`。追加したパスキーは残る |

## 管理者が出した回復

実装: `native/src/app/recovery.cpp`

管理者が WebSocket の `account_recovery.issue` で出した値 (15 分で消える) を使い、新しいパスキーを登録する。

| 名前 | 口 | 認証と認可 | 副作用 |
|---|---|---|---|
| [`passkey.recovery-begin`](#passkeyrecovery-begin) | `POST /api/auth/passkey/recovery-begin` | 不要。`token` が鍵になる | あり。登録の記録を、300 秒か `token` の残りの短い方だけ置く。`token` は使い切らない |
| [`passkey.recovery-finish`](#passkeyrecovery-finish) | `POST /api/auth/passkey/recovery-finish` | 不要。`token` と `ceremonyId` が鍵になる | あり。指定のパスキー、全端末のログイン、回復コード、待っている回復を失効させる。つながっている画面も切る |

### passkey.recovery-begin

回復の登録を始める。
回数の上限: 接続元ごとに 60 秒で 15 回 (finish と合わせて数える)。

要求は `token` (43 文字)。成功は `{ ceremonyId, options }`。

固有の拒否: 401 `Invalid or expired recovery token`。管理者に出し直してもらう。

### passkey.recovery-finish

新しいパスキーを登録し、管理者が選んだ古いパスキーを失効させる。

要求は `token`、`ceremonyId`、`response`。成功は `{ recovered: true }`。トークンは返さないので、新しいパスキーでログインする。

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 401 | `Recovery ceremony expired or invalid` | 記録が無い、期限切れ、`token` と合わない | begin からやり直す |
| 401 | `Recovery authorization changed` | 本人か、出した管理者の状態が変わった | 管理者に出し直してもらう |
| 400 | `Passkey registration failed verification` | `response` が合わない | begin からやり直す |
| 400 | `This passkey is already registered. Use a different authenticator.` | 登録済みのパスキー | 別の端末で作る |

| 入力・状況 | 期待結果 |
|---|---|
| 使い終わった `token` で始める | 401 |
| begin をした後、`token` を別の値にして終える | 401 |

## 本人がする回復

実装: `native/src/app/self_recovery.cpp`、`native/src/app/passkey.cpp`

前もって控えたコードで新しいパスキーを登録し、24 時間待ってから確定する。管理者 (連携で管理者になる人を含む) は使えない。
回復コードの鍵が無い配備では、`passkey.recovery-code-status` と `passkey.recovery-request-cancel` を除いて 501 を返す。

begin と finish の 4 つの口は、口ごとに 60 秒で、接続元ごとに 15 回、近い接続元の範囲ごとに 600 回、全体で 6000 回を上限とする。

| 名前 | 口 | 認証と認可 | 副作用 |
|---|---|---|---|
| [`passkey.recovery-code-status`](#passkeyrecovery-code-status) | `POST /api/auth/passkey/recovery-code-status` | 利用者の Bearer。自分の分だけ | なし |
| [`passkey.recovery-code-issue`](#passkeyrecovery-code-issue) | `POST /api/auth/passkey/recovery-code-issue` | 利用者の Bearer。`canIssueWithoutProof` でなければ `recovery_code.issue` の証明 | あり。前のコードと、待っている回復を無効にする |
| [`passkey.recovery-code-begin`](#passkeyrecovery-code-begin) | `POST /api/auth/passkey/recovery-code-begin` | 不要。`code` が鍵になる | あり。登録の記録を 300 秒置く。待っている回復があるときに使うと、回復とコードの両方を取り消す |
| [`passkey.recovery-code-finish`](#passkeyrecovery-code-finish) | `POST /api/auth/passkey/recovery-code-finish` | 不要。`ceremonyId` が鍵になる | あり。待っているパスキーと回復の要求を保存し、本人へ知らせる。今のパスキーは残る |
| [`passkey.recovery-confirm-begin`](#passkeyrecovery-confirm-begin) | `POST /api/auth/passkey/recovery-confirm-begin` | 不要 | あり。確定の記録を 300 秒置く |
| [`passkey.recovery-confirm-finish`](#passkeyrecovery-confirm-finish) | `POST /api/auth/passkey/recovery-confirm-finish` | 不要。待っているパスキーの署名 | あり。古いパスキー、全端末のログイン、コードを失効させ、新しいパスキーを有効にする。つながっている画面も切る |
| [`passkey.recovery-request-cancel`](#passkeyrecovery-request-cancel) | `POST /api/auth/passkey/recovery-request-cancel` | 利用者の Bearer と `recovery_request.cancel` の証明 | あり。待っているパスキーと、使われたコードを無効にし、本人へ知らせる |

### passkey.recovery-code-status

コードを控えたか、待っている回復があるかを見る。

要求は `{}`。成功は次のとおり。

| 項目 | 型 | 内容 |
|---|---|---|
| `hasActiveCode` | 真偽 | 使えるコードがあるか |
| `canIssueWithoutProof` | 真偽 | 証明なしで発行できるか。使えるコードが無く、アカウントを作るか回復を確定してから 15 分以内のときだけ `true` |
| `pendingRecovery` | null か `{ requestId, createdAt, eligibleAt, device }` | 待っている回復。`device` は null のことがある |

### passkey.recovery-code-issue

コードを作り、1 回だけ見せる。
回数の上限: 利用者ごとに 3600 秒で 10 回。

要求は `{}`。成功は 201 で `{ code, issuedAt }`。コードは二度と読めない。応答を受け取れなければ、作り直す。

固有の拒否: 409 `A recovery code already exists; reissue it from your profile` (証明なしの発行が、別の発行と重なった)、
401 `Recovery code is invalid or can no longer be used` (管理者なので使えない)。

### passkey.recovery-code-begin

コードを使い、新しいパスキーの登録を始める。

要求は `code` (256 バイトまで)。成功は `{ ceremonyId, options }`。

| status | `error` か `code` | 条件 | 復旧 |
|---|---|---|---|
| 401 | `Recovery code is invalid or can no longer be used` | 形が違う、無い、使用済み、管理者、止まっている。どれかは示さない | コードを確かめるか、管理者に頼む |
| 409 | `recovery_conflict` | 同じコードで 2 回目を始めた。安全のため全部取り消す | 管理者に回復を頼む |

### passkey.recovery-code-finish

新しいパスキーを登録し、24 時間の待ちに入る。

要求は `ceremonyId` と `response`。成功は 202 で `{ pending: true, eligibleAt }`。

固有の拒否: 401 で `Recovery expired; scan the QR code again`、`Passkey registration failed verification`、または begin と同じ
`Recovery code is invalid or can no longer be used`。どれも begin からやり直す。

### passkey.recovery-confirm-begin

待ちが終わった回復の確定を始める。

要求は `{}`。成功は `{ confirmId, options }`。

### passkey.recovery-confirm-finish

登録しておいたパスキーで回復を確定し、ログインする。

要求は `confirmId` と `response`。成功は
`{ recovered: true, user: { id, login, displayName, role, needsProfile }, accessToken, refreshToken }`。

| status | `error` か `code` | 条件 | 復旧 |
|---|---|---|---|
| 409 | `recovery_waiting` | まだ 24 時間が過ぎていない。`error` に時刻が入る | 時刻まで待ち、begin からやり直す |
| 403 | `This recovery is on hold; contact an administrator` | 管理者が止めた | 管理者に連絡する |
| 401 | `No pending recovery for this passkey` | 待っている回復が無い、取り消された | 初めからやり直す |
| 401 | `Challenge expired; try again`、`Passkey signature failed` | 記録が無い、署名が合わない | begin からやり直す |
| 401 | `Recovery authorization changed; start again` | 待つ間に、コードやログインの状態が変わった | 初めからやり直す |

### passkey.recovery-request-cancel

待っている回復を、今のパスキーで取り消す。

要求は `requestId`。成功は `{ cancelled: true }`。固有の拒否: 409 `No recovery is pending`。

| 入力・状況 (本人がする回復) | 期待結果 |
|---|---|
| 登録の 1 時間後に確定する | 409 `recovery_waiting`。古いパスキーは使える |
| 待つ間に、同じコードで begin をもう一度呼ぶ | 409 `recovery_conflict`。回復とコードが無効になる |
| 待つ間に取り消してから確定する | 401 |
