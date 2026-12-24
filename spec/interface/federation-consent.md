---
title: アカウントの連携と、サービスの権限の確認の API
type: interface
service: cernere
domain: account-federation
status: implemented
---

# アカウントの連携と、サービスの権限の確認の API

一人が持つ複数のアカウントを一つにまとめる口と、サービスへ渡す情報を本人が決める口を定める。連携の考え方は
[アカウント連携の設計](../plan/2026-10-15-account-federation-design.md)、権限の確認の流れは
[認証フロー一覧](auth-flows.md#サービスの権限確認-同意2026-10-15) にある。権限の確認は `authorization` の領域に属する。

## 共通の決まり

- 答え方はすべて `単発`、`waitMs` は 1000、使う相手は `browser`。どの応答にも `Cache-Control: no-store` が付く。
- 共通の拒否は [README](README.md#共通の拒否) にある。
- 「証明」は[本人の操作の確認](passkey.md#本人の操作の確認)で受け取り、`X-Cernere-Action-Proof` に入れる。
- 連携の口の本文は 8192 バイトまで。超えると 400 になる。

## 端末の追加と参加

実装: `native/src/app/federation_http.cpp`

加わる端末と、迎える端末 (承認する側) が、QR と 4 桁の番号で結び付く。加わる端末がログインしていなければ新しいアカウントを作り
(`new_device`)、ログインしていればそのアカウントが加わる (`existing_account`)。

```text
QR を加わる端末が出す   request-create → request-claim → request-approve → 終える
QR を迎える端末が出す   invite-create  → invite-claim  → request-approve → 終える
終え方                  new_device は passkey.signup-finish、existing_account は federation.join-complete
```

| `state` | 意味 | 次に進む操作 |
|---|---|---|
| `open` | QR が読まれるのを待っている | `request-claim`、`invite-claim` |
| `claimed` | 読まれた。番号の確認を待っている | `request-approve` |
| `approved` | 承認された | `passkey.signup-finish`、`join-complete` |
| `completed` | 加わった | なし |
| `locked` | 番号を 3 回間違えた。もう使えない | なし。作り直す |

始めてから 600 秒で消える。進んでも延びない。期限切れと、QR の二度目の読み取りは、どの口でも次の拒否になる。

| status | `code` | 条件 | 復旧 |
|---|---|---|---|
| 500 | `federation_join_expired` | 期限切れ、無い、QR が使用済み | 初めからやり直す。status は 500 だが、内部の失敗ではない |

| 名前 | 口 | 呼ぶ側 | 認証と認可 | 副作用 | 回数の上限 |
|---|---|---|---|---|---|
| [`federation.request-create`](#federationrequest-create) | `POST /api/federation/request-create` | 加わる端末 | 任意の Bearer | あり。追加の記録を作る | 600 秒で、接続元ごとに 10 回、近い接続元の範囲ごとに 600 回、全体で 6000 回 |
| [`federation.invite-create`](#federationinvite-create) | `POST /api/federation/invite-create` | 迎える端末 | 利用者の Bearer | あり。追加の記録を作る | 利用者ごとに 600 秒で 10 回 |
| [`federation.invite-claim`](#federationinvite-claim) | `POST /api/federation/invite-claim` | 加わる端末 | 任意の Bearer と `token` | あり。`token` を使い切り、`claimed` にする | 接続元ごとに 600 秒で 30 回 |
| [`federation.request-claim`](#federationrequest-claim) | `POST /api/federation/request-claim` | 迎える端末 | 利用者の Bearer と `token` | あり。`token` を使い切り、`claimed` にする | 利用者ごとに 600 秒で 30 回 |
| [`federation.request-status`](#federationrequest-status) | `POST /api/federation/request-status` | 加わる端末 | `deviceSecret` | なし | 接続元ごとに 600 秒で 600 回 |
| [`federation.request-describe`](#federationrequest-describe) | `POST /api/federation/request-describe` | 迎える端末 | 利用者の Bearer。自分が迎えるものだけ | なし | 無し |
| [`federation.request-approve`](#federationrequest-approve) | `POST /api/federation/request-approve` | 迎える端末 | 利用者の Bearer と `federation.approve` の証明 | あり。`approved` にする | 追加ごとに 600 秒で 10 回 |
| [`federation.join-complete`](#federationjoin-complete) | `POST /api/federation/join-complete` | 加わる端末 | 利用者の Bearer、`deviceSecret`、`federation.join` の証明 | あり。連携に加え、全員へ知らせる | 無し |

Bearer が任意の口では、付けた Bearer が無効なら 401 になる。新しい端末として加わるときは付けない。

### federation.request-create

加わる端末が、QR と 4 桁の番号を出す。

要求は `{}`。成功は `{ requestId, expiresIn: 600, deviceSecret, code, approveUrl }`。`deviceSecret` は、この端末だけが持つ。
`approveUrl` を QR にする。

### federation.invite-create

迎える端末が、QR を出す。

要求は `{}`。成功は `{ requestId, expiresIn: 600, joinUrl }`。番号は、読んだ端末に出る。

### federation.invite-claim

加わる端末が、`joinUrl` の QR を読む。

要求は `token` (`joinUrl` の `#t=` の後)。成功は `{ requestId, code, deviceSecret, kind, expiresIn }`。

固有の拒否: 400 `Scan this code on the device you want to add` (QR を出したのと同じアカウント)。`token` は使い切りなので、QR から作り直す。

### federation.request-claim

迎える端末が、`approveUrl` の QR を読む。

要求は `token`。成功は次の「追加の様子」。

| 項目 | 型 | 内容 |
|---|---|---|
| `requestId`、`approvalResource` | UUID | 追加の ID。証明の `resource` には `approvalResource` を使う |
| `state` | 文字列 | 上の状態の表 |
| `kind` | null か `new_device` か `existing_account` | まだ読まれていなければ null |
| `device` | 文字列か null | 加わる端末の種類 |
| `expiresIn` | 整数 | 残りの秒 |
| `joinerServices` | `{ kind, key, name }` の配列 | 加わるアカウントが使っていたサービス。`new_device` なら空 |
| `joinerUserId` | null | 常に null。相手の ID は見せない |

固有の拒否: 400 `Scan this code on another account's device` (加わる側と同じアカウント)。

### federation.request-status

加わる端末が、承認を待つ (2.5 秒ごと)。

要求は `requestId` と `deviceSecret`。成功は `{ state, kind, expiresIn }`。

固有の拒否: 404 `Sign-in transfer not found` (`deviceSecret` が違う)。

### federation.request-describe

迎える端末が、追加の様子を見る (QR を出している間は 2.5 秒ごと)。

要求は `requestId`。成功は「追加の様子」。固有の拒否: 404 `Sign-in transfer not found` (自分が迎えるものでない)。

### federation.request-approve

迎える端末で番号を入れ、承認する。

要求は `requestId` と `code` (4 桁)。成功は「追加の様子」。番号が違っても証明は使い切るので、毎回取り直す。

| status | `error` か `code` | 条件 | 復旧 |
|---|---|---|---|
| 400 | `federation_join_code_mismatch` | 番号が違う (2 回目まで) | 番号を確かめ、証明を取り直す |
| 409 | `federation_join_code_locked` | 3 回目の番号違い | 初めからやり直す |
| 409 | `This sign-in transfer cannot be approved now` | 読まれていない、もう承認した | 様子を見直す |
| 403 | `approval_required`、`account_locked`、`federation_founder_detached` | `new_device` で、迎える側がサービスを使えない | 許可を待つか、管理者に連絡する |
| 404 | `Sign-in transfer not found` | 自分が迎えるものでない | QR を読み直す |

### federation.join-complete

ログイン中のアカウントを、承認された連携に加える。

要求は `requestId` と `deviceSecret`。成功は[連携の様子](#federationdescribe)。加わると、役割が変わって今の access token が
使えなくなることがある。そのときは取り直す。

| status | `error` か `code` | 条件 | 復旧 |
|---|---|---|---|
| 404 | `Sign-in transfer not found` | `deviceSecret` が違う | 初めからやり直す |
| 409 | `This sign-in transfer is not approved yet` | 承認されていない | 承認を待つ |
| 409 | `This sign-in transfer was already used` | もう加わった、同時に呼んだ | 連携の様子を見る |
| 403 | `This sign-in transfer belongs to another account` | 別のアカウントで始めた、`new_device` だった | 始めたアカウントで終える |
| 409 | `federation_join_refused` | もう別の連携に入っている、10 個を超える、番号が抜けた連携で使われている | `error` の理由を見て、先に外す |

| 入力・状況 | 期待結果 |
|---|---|
| 同じ QR を 2 台で読む | 後の方は 500 `federation_join_expired` |
| 違う番号を 3 回入れる | 400、400、409。`state` は `locked` |
| 承認の前に `join-complete` を呼ぶ | 409。証明は使い切り |

## 連携の様子と設定

実装: `native/src/app/federation_http.cpp`

### federation.describe

自分の連携を読む。

口は `POST /api/federation/describe`。利用者の Bearer が要り、副作用は無い。要求は `{}`。成功は次のとおり。

| 項目 | 型 | 内容 |
|---|---|---|
| `federationId` | UUID か null | 連携していなければ null |
| `subjectId` | UUID | サービスに渡す番号。連携していなければ自分の利用者 ID |
| `primaryUserId` | UUID | 主のアカウント |
| `revision` | 整数 | 変えるたびに増える。連携していなければ 0 |
| `members` | 配列 | `{ userId, displayName, joinedVia, joinedAt, isPrimary, isSelf, isFounder, passkeyCount }`。連携していなければ空。`displayName` は null のことがある |

`joinedVia` は `founder`、`qr_new_device`、`qr_existing_account`。

### federation.my-services

自分の番号で使っているサービスを読む。加わる前に、見えなくなるものを示すために使う。

口は `POST /api/federation/my-services`。利用者の Bearer が要り、副作用は無い。要求は `{}`。成功は
`{ services: [{ kind, key, name }] }` で、`kind` は `project` か `oidc_client`。

### federation.set-primary

主のアカウントを変える。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/federation/set-primary` |
| 認証と認可 | 今の主の Bearer と、`federation.set_primary` の証明 (`resource` は連携の ID) |
| 副作用 | あり。主を変え、全員へ知らせる。サービスに渡す番号は変わらない |

要求は `userId` (新しい主) と `expectedRevision` (読んだ時の `revision`)。成功は連携の様子。

| status | `code` | 条件 | 復旧 |
|---|---|---|---|
| 409 | `federation_revision_conflict` | 読んだ後に連携が変わった | 読み直してから出し直す |
| 403 | `federation_not_primary` | 自分が主でない | 主のアカウントで行う |
| 400 | `federation_not_member`、`federation_unchanged` | 相手が連携に居ない、もう主である | 読み直す |
| 404 | なし (`This account is not federated`) | 連携していない | 不要 |

### federation.remove

アカウントを連携から外すか、自分が抜ける。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/federation/remove` |
| 認証と認可 | 主か、抜ける本人の Bearer と、`federation.remove` の証明 (`resource` は `<連携の ID>:<外す利用者 ID>`) |
| 副作用 | あり。外して、全員へ知らせる。残りが 1 つになるなら連携を閉じる。主が抜けたら、初めに加わった人が主になる |

要求は `userId` (外す人) と `expectedRevision`。成功は、呼んだ人の連携の様子。
拒否は `federation.set-primary` の表から `federation_not_primary` と `federation_unchanged` を除き、403 `federation_not_allowed`
(主でない人が、ほかの人を外そうとした) を足したもの。

| 入力・状況 | 期待結果 |
|---|---|
| 2 つだけの連携から 1 つを外す | 連携が閉じる。成功の `federationId` は null |
| 古い `expectedRevision` で主を変える | 409 `federation_revision_conflict`。何も変わらない |
| 主でない人が自分を外す | 抜けられる |

## サービスの権限の確認

実装: `native/src/app/consent_flow.cpp`、`native/src/app/signup_fields.cpp`

ログインの途中で `consent_required` を受け取ると、`consentUrl` に 10 分の券が入っている。画面は券で内容を読み、本人の判断を送る。
券は、初めの判断が受け付けられたときに使い切る。入力の誤りで断られたときは残る。

二つの口に共通の認証は次のとおり。ログインしているなら Bearer を付ける。無効な Bearer は、付けていないのと同じに扱う。

| status | `code` | 条件 | 復旧 |
|---|---|---|---|
| 401 | `consent_session_required` | Bearer が無く、券がサービス経由で作られたか、`Origin` が Cernere の画面でない | Cernere にログインする |
| 403 | `consent_session_required` | 券とは別の人でログインしている | 正しい人でログインし直す |
| 404 | `consent_ticket_expired` | 券が無い、期限切れ、使用済み | サービスのログインからやり直す |
| 404 | `consent_subject_gone` | サービスが止まった | 不要 |

### consent-ticket.read

確認の画面に出す内容を読む。

| 項目 | 内容 |
|---|---|
| 口 | `GET /api/consent/ticket?ticket=` |
| 認証と認可 | 上の表 |
| 副作用 | なし |

`ticket` は 32〜128 文字。画面と同じ origin への `GET` には、ブラウザーは `Origin` を付けない。そのため、ログインしていない人の
画面では 401 になり、先に Cernere へのログインが要る。

成功は次のとおり。

| 項目 | 型 | 内容 |
|---|---|---|
| `serviceName` | 文字列 | サービスの名前 |
| `subjectKind` | 文字列 | `project` |
| `satisfied` | 真偽 | もう足りているか |
| `view` | 組 | `version`、`declared`、`reconsent` と、`required`、`recommended` の権限の一覧 |
| `signupFields` | null か `{ version, fields }` | サービスが聞く項目。形は[入力項目の設計](../plan/2026-10-15-service-signup-fields-design.md) |

権限の 1 件は `{ key, kind, level, purpose, visibleTo, sharedBeyondSelf, privacyDependent, isNew, decision }`。`purpose` と
`decision` は null のことがある。`decision` は `granted` か `denied`。

### consent-ticket.decide

本人の判断を保存し、サービスへ戻る先を受け取る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/consent/decide` |
| 認証と認可 | 上の表 |
| 副作用 | あり。判断と入力した項目を保存し、断った権限のデータを消す。許したら `authCode` を 60 秒置く |

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `ticket` | 文字列 | 必須 | 32〜128 文字 |
| `decision` | 文字列 | 必須 | `grant` か `deny` |
| `recommended` | 文字列の配列 | 任意 | 許す推奨の権限の `key`。100 件、1 件 160 文字まで。入れないものは断ったことになる |
| `fields` | 項目名と値の組 | 任意 | `signupFields` の項目。項目名は 128 文字まで |

知らない項目は 400。成功は 200 で、次のどれか。`deny` のときは判断だけを記録し、`authCode` の代わりに
`consent_denied` を渡す。

| `kind` | ほかの項目 | 画面がすること |
|---|---|---|
| `post_message` | `origin`、`message: { type: "cernere:auth", authCode?, error?, state? }` | 開いた元へ `message` を送る |
| `redirect` | `url` | `url` へ移る。`code` か `error` が付いている |
| `none` | なし | 終わったことを示す |

| status | `code` | 条件 | 復旧 |
|---|---|---|---|
| 422 | `signup_fields_invalid` | 入力の誤り。本文の `fieldErrors` に、項目ごとの理由が入る | 直して、同じ券で送り直す |
| 409 | `consent_declaration_changed` | 見ている間に、サービスの求める権限が変わった | サービスのログインからやり直す |
| 409 | `consent_ticket_used` | 同じ券の判断が、先に受け付けられた | 不要 |
| 403 | `consent_required` | 判断を保存しても足りない。何も保存しない | サービスのログインからやり直す |
| 403 | `approval_required`、`account_locked` | 途中で、サービスを使えなくなった | 許可を待つか、管理者に連絡する |

| 入力・状況 | 期待結果 |
|---|---|
| 必須の項目を空にして許す | 422。券は残り、何も保存されない |
| 同じ券で 2 回許す | 2 回目は 404 か 409 |
| 断る | 戻る先に `consent_denied` が入る。前の判断は変わらない |
