---
title: サービスのセッションと操作の許可の API
type: interface
service: cernere
domain: authentication
status: implemented
---

# サービスのセッションと操作の許可の API

利用者のログインを引き取ったサービスが、そのログインが今も有効かを確かめ、大事な操作を一つずつ許可してもらう口を定める。
考え方と守ることは、次の文書が正本である。ここには口ごとの形だけを書く。

- [操作の許可](../feature/composite-operation-guard.md)、[ほかのサービスへの受け渡し](../feature/composite-operation-delegation.md)、
  [大きな本文の受け渡し](../feature/composite-bounded-upload.md)、[本人の情報](../feature/composite-scoped-identity.md)

口はすべて `POST /api/auth/service/<動作>` で、`単発`。データベースと Redis と署名の検証だけで答え、外のサービスは待たない。
共通の拒否は [README](./README.md#共通の拒否) にある。どの口も、[サービス間の接続](service-link.md#service-linkcommand)からも同じ結果で頼める。

実装: `native/src/app/service.cpp` (本人の情報は `native/src/app/identity.cpp` も使う)

## 共通の決まり

### 認証

- `Authorization: Bearer` に、呼ぶサービスの project token ([`auth.project.login`](./service-auth.md#authprojectlogin)) を付ける。
- 自分のセッションについて呼ぶ口は、本文に次の二つも付ける。以下では「セッションの証明」と書く。

| 項目 | 型 | 内容 |
|---|---|---|
| `projectToken` | 文字列 (1〜16384 文字) | [`auth.code.exchange`](./service-auth.md#authcodeexchange) で受け取ったもの |
| `sessionBinding` | 文字列 | サービスが乱数で作ったセッション ID の SHA-256 (base64url、43 文字) |

セッションの証明を付ける口は、project の資格の世代、署名、利用者と端末の失効、利用許可、連携、サービスへの同意を、
毎回今の値で確かめる。ログインの後に同意の内容が変わると、そのログインは使えなくなる。

### 共通の拒否

| status | `code` | 条件 | 復旧 |
|---|---|---|---|
| 401 | なし | project token かセッションの証明が使えない。結び付けていないか、`revoke` した後である | 利用者のログインからやり直す |
| 403 | `account_locked`、`federation_founder_detached`、`approval_required` | [利用許可の拒否](./service-auth.md#利用許可の拒否) | 同左 |
| 400 | なし | 項目が足りない、余分な項目がある、形が違う | 要求を直す |

余分な項目は読み飛ばさずに断る。拒否はすべて、理由の種類だけを認証の記録に残す。

### セッションの状態

| 今の状態 | 操作 | 次の状態と応答 |
|---|---|---|
| 未結び付け | `bind` | 有効。200 |
| 未結び付け | ほかの操作 | 変更なし。401 |
| 有効 | 同じ `sessionBinding` の `bind` | 変更なし。200 |
| 有効 | 別の `sessionBinding` の操作 | 変更なし。401 |
| 有効 | `revoke` | 終了。200 |
| 終了 | どの操作も (`bind` と `revoke` を含む) | 変更なし。401 |

期限は、code の交換から 900 秒。延ばす口は無い。期限を過ぎると、どの操作も 401 になる。

### 一回限りの券

`permit`、`delegationToken`、`arrivalToken` は 30 秒で切れ、一度だけ使える。`receipt` は一度だけ使え、予約の期限で切れる。
同じ `requestId` での発行は一度だけで、二度目は `409`、`operation_already_attempted` になる。応答を受け取れなかったときに
同じ `requestId` で送り直しても、券は手に入らない。操作をまだ実行していないと分かる場合だけ、新しい `requestId` でやり直す。

### 回数の上限

| 口 | 数える単位 | 上限 |
|---|---|---|
| `bind`、`check`、`revoke`、`authorize`、`consume` (`identity-*` の内側の `consume` も) | サービスと利用者の組。合計で数える | 60 秒に 300 回 |
| `delegate`、`delegate-upload` | 渡す側のサービスと利用者の組。合計で数える | 60 秒に 300 回 |
| `consume-delegation` | 受ける側のサービス | 60 秒に 1000 回 |
| `begin-upload`、`finalize-upload`、`cancel-upload` | 受ける側のサービス。合計で数える | 60 秒に 1000 回 |

## セッション

### service.session.bind

引き取ったログインを、サービス自身のセッション一つに結び付ける。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/service/bind` |
| 認証と認可 | project token とセッションの証明 |
| 副作用 | あり。結び付きを Redis に、ログインの残り時間だけ残す |
| 使う相手 | `aedilis`、`corpus`、`ostiarius`、`tendentia` |

要求はセッションの証明の二項目だけ。応答 (200) は次のとおり。

| 項目 | 型 | 内容 |
|---|---|---|
| `user` | object | `id` (連携の番号)、`displayName`、`role`、`email` (常に null) |
| `projectKey` | 文字列 | 呼んだサービスの project |
| `expiresAt` | 文字列 | ログインの期限 (ISO 8601) |

固有の拒否は、別の `sessionBinding` に結び付いているか終わっているときの 401 だけ。

| 入力 | 期待結果 |
|---|---|
| 交換したばかりの `projectToken` | 200 |
| 同じ内容でもう一度 | 200。何も変わらない |
| 別の `sessionBinding` | 401 |

### service.session.check

結び付けたログインが今も有効かを確かめ、利用者の今の情報を読む。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/service/check` |
| 認証と認可 | project token とセッションの証明 |
| 副作用 | なし |
| 使う相手 | `aedilis`、`corpus`、`ostiarius`、`tendentia` |

要求と応答は `service.session.bind` と同じ。固有の拒否は無い。

| 入力 | 期待結果 |
|---|---|
| 結び付けたセッション | 200 |
| `bind` の前 | 401 |
| 発行の後に利用者が失効した、または同意を変えた | 401 |

### service.session.revoke

サービスからのログアウト。結び付けたログインを終わらせる。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/service/revoke` |
| 認証と認可 | project token とセッションの証明 |
| 副作用 | あり。終了の印を、元の期限まで残す |
| 使う相手 | `aedilis`、`corpus`、`ostiarius`、`tendentia` |

要求はセッションの証明だけ。応答 (200) は `revoked: true`。二度目は 401 になる。応答を受け取れなかったときに
送り直して 401 が返れば、そのログインはもう使えない。

| 入力 | 期待結果 |
|---|---|
| 有効なセッション | 200。その後の `check` は 401 |
| 終わったセッション | 401 |

## 自分のデータへの操作

`authorize` で許可を受け、`consume` で使い切ってから、サービスが自分のデータを変える。
操作の一覧 (`service_operations`) は、管理者が project の定義に登録する。ほかのサービスから
[利用者の証明](service-link.md#利用者の証明)で受けてよい操作は、`session_operations` にも名前を書く。

### service.operation.authorize

一つの操作の許可 (`permit`) を受け取る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/service/authorize` |
| 認証と認可 | project token とセッションの証明。操作が登録済みで、その権限をすべて利用者が許していること。`risk` が `read` 以外なら、明示の同意も要る |
| 副作用 | あり。`requestId` を使用済みにし、30 秒の券を作る |
| 使う相手 | `aedilis`、`corpus`、`ostiarius`、`tendentia` |

要求は、セッションの証明と次の四項目。すべて必須。

| 項目 | 型 | 値域 |
|---|---|---|
| `action` | 文字列 | 登録済みの操作の名前。2〜128 文字 |
| `resource` | 文字列 | 対象。1〜512 文字 |
| `contentDigest` | 文字列 | 本文の SHA-256 (base64url、43 文字)。本文が無ければ空の本文の値 |
| `requestId` | 文字列 | UUID。操作ごとに新しく作る |

応答 (200) は `permit:文字列`、`expiresIn` (30)、`risk` (`read`、`sensitive_read`、`important` のどれか)。
`risk` が自分の分類と違えば、サービスは操作をやめる。

| status | `code` | 条件 | 復旧 |
|---|---|---|---|
| 403 | なし | 操作が登録されていない、権限が無い、明示の同意が無い | 管理者の登録か、利用者の同意を直す |
| 409 | `operation_already_attempted` | 同じ `requestId` を使った | [一回限りの券](#一回限りの券) |

| 入力 | 期待結果 |
|---|---|
| 登録済みで同意済みの操作 | 200 |
| 登録されていない `action` | 403 |
| 同じ `requestId` をもう一度 | 409 |

### service.operation.consume

受け取った許可を、実行の直前に使い切る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/service/consume` |
| 認証と認可 | `authorize` と同じ。今の設定と同意で、もう一度確かめる |
| 副作用 | あり。券を消す |
| 使う相手 | `aedilis`、`corpus`、`ostiarius`、`tendentia` |

要求は `authorize` と同じ値に、`permit` (32〜512 文字) を足したもの。応答 (200) は `allowed` (`true`)、`requestId`、`risk`。
この後の実行は、サービスが自分の権限の確認を済ませてから一度だけ行う。

| status | 条件 | 復旧 |
|---|---|---|
| 403 | 券が無い、期限切れ、使用済み、または `authorize` のときと値が違う。値が違っても券は消える | 新しい `requestId` で `authorize` からやり直す |

| 入力 | 期待結果 |
|---|---|
| `authorize` と同じ値と `permit` | 200 |
| 同じ `permit` をもう一度 | 403 |
| 違う `resource` | 403。正しい値での送り直しも 403 |

## ほかのサービスへの受け渡し

利用者の代わりに、別のサービスの操作を一回だけ呼ぶ。渡す側が `delegate` で券を作り、受ける側が `consume-delegation` で使い切る。

### 渡す操作の形

以下では「操作の七項目」と書く。すべて文字列で必須。

| 項目 | 値域 |
|---|---|
| `action` | 受ける側に登録された操作。英字で始まる 2〜128 文字 (`A-Z a-z 0-9 _ . : -`) |
| `method` | `GET`、`HEAD`、`POST`、`PUT`、`PATCH`、`DELETE` |
| `path` | 正規の形の path と query。`/` で始まる 1〜4096 文字。`//` で始まる、`#` を含む、`..` が残るものは不可 |
| `resource` | `path` と同じ値 |
| `contentDigest` | 本文の SHA-256 (base64url、43 文字) |
| `headersDigest` | 意味を持つヘッダの SHA-256 (base64url、43 文字) |
| `requestId` | UUID |

### service.delegation.issue

別のサービスの一つの操作に使う券を作る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/service/delegate` |
| 認証と認可 | 渡す側の project token とセッションの証明。渡す側に `delegate.<受ける側>.<操作>` の登録と明示の同意があり、受ける側にも操作の登録と明示の同意があること。両方の `risk` が同じこと |
| 副作用 | あり。`requestId` を使用済みにし、30 秒の券を作る |
| 使う相手 | `corpus` |

要求は、操作の七項目、セッションの証明、次の二項目。

| 項目 | 型 | 値域 |
|---|---|---|
| `targetProject` | 文字列 | 受ける側の project の `key`。1〜128 文字。自分自身は不可 |
| `targetAudience` | 文字列 | 受ける側に登録された `hub_url` と同じ URL |

応答 (200) は `delegationToken:文字列`、`requestId`、`expiresAt` (発行から 30 秒か、ログインの期限の早い方)。

| status | `code` | 条件 | 復旧 |
|---|---|---|---|
| 403 | なし | 受ける側が無い、どちらかの登録か同意が無い、`risk` が違う、`targetAudience` が登録と違う | 登録か同意を直す |
| 409 | `operation_already_attempted` | 同じログインで同じ `requestId` を使った | [一回限りの券](#一回限りの券) |

| 入力 | 期待結果 |
|---|---|
| 両方に登録と同意がある操作 | 200 |
| 受ける側への同意が無い | 403 |
| `path` が `/x/../records` | 400 |

### service.delegation.consume

受け取った要求の券を確かめ、誰の代わりかを知る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/service/consume-delegation` |
| 認証と認可 | 受ける側の project token。券の宛先が自分で、実際に届いた要求と券の内容が同じこと |
| 副作用 | あり。券を消す |
| 使う相手 | `aedilis`、`bibliotheca`、`corpus`、`volputas` |

要求は、操作の七項目と `delegationToken` (43 文字)。七項目は、届いた要求から自分で計算する。

| 応答 (200) | 型 | 内容 |
|---|---|---|
| `allowed` | 真偽 | `true` |
| `requestId`、`projectKey`、`sourceProject` | 文字列 | 要求の番号、受ける側、渡す側 |
| `risk` | 文字列 | 受ける側の登録の分類。自分の分類と違えば実行しない |
| `expiresAt` | 文字列 | 券の期限 |
| `user` | object | `service.session.bind` と同じ形 |

| status | 条件 | 復旧 |
|---|---|---|
| 401 | 渡す側のログインが終わった | 渡す側のログインからやり直す |
| 403 | 券が無い、期限切れ、使用済み、宛先か内容が違う、発行の後に設定か同意が変わった | 渡す側が新しい `requestId` でやり直す |

宛先か内容が違うだけの要求では券は消えないので、30 秒以内なら正しい要求で使える。

| 入力 | 期待結果 |
|---|---|
| 宛先のサービスから、同じ内容で | 200 |
| 違う `method` | 403 |
| 使い終わった券 | 403 |

## 大きな本文の受け渡し

本文を受け切るまでに 30 秒を超えるものは、受け始める前に予約し、受け切ってから確かめる。
対象は、受ける側の登録に `upload` の上限がある `important` の操作だけである。

### service.upload.delegate

渡す側が、大きな本文を一回だけ送るための券を作る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/service/delegate-upload` |
| 認証と認可 | `service.delegation.issue` と同じ。受ける側の登録に `upload` があること |
| 副作用 | あり。`requestId` を使用済みにし、30 秒の券を作る |
| 使う相手 | `corpus` |

要求は `service.delegation.issue` の項目に `byteLength` (整数、1〜2147483648) を足したもの。
応答 (200) は `arrivalToken:文字列`、`requestId`、`expiresAt`。

固有の拒否は `service.delegation.issue` と同じ。加えて、`byteLength` が受ける側の上限を超えるか、
操作が `important` でないか、`upload` の登録が無ければ 403。

| 入力 | 期待結果 |
|---|---|
| 上限以内の `byteLength` | 200 |
| 上限を 1 バイト超える `byteLength` | 403 |
| 同じ `requestId` をもう一度 | 409 |

### service.upload.begin

受ける側が、本文を読み始める前に予約する。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/service/begin-upload` |
| 認証と認可 | 受ける側の project token。券の宛先が自分であること |
| 副作用 | あり。`arrivalToken` を使い切り、予約を作る |
| 使う相手 | `corpus`、`volputas` |

要求は、操作の七項目から `contentDigest` を除いた六項目と、次の四項目。すべて必須。

| 項目 | 型 | 値域 |
|---|---|---|
| `arrivalToken` | 文字列 | 43 文字 |
| `requestBinding` | 文字列 | 受ける側が乱数で作る 43 文字の base64url |
| `risk` | 文字列 | `important` |
| `limits` | object | `maximumBytes` (1〜2147483648) と `timeoutSeconds` (1〜300)。受ける側の口の上限 |

応答 (200) は `receipt:文字列`、`requestId`、`risk`、`byteLength`、`contentDigest` (渡す側が申告した値)、
`limits` (登録と要求の小さい方)、`expiresAt` (予約の期限。開始から `timeoutSeconds` か、ログインの期限の早い方)。

固有の拒否は、渡す側のログインが終わったときの 401 と、券が無い、期限切れ、使用済み、内容か設定が合わないときの 403。
どちらも、渡す側から新しい券でやり直す。

| 入力 | 期待結果 |
|---|---|
| 登録の上限が 60 秒、要求が 120 秒 | 200。`limits.timeoutSeconds` は 60 |
| 使い終わった `arrivalToken` | 403 |

### service.upload.finalize

受け切った本文が予約と同じかを確かめ、実行の許可を受け取る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/service/finalize-upload` |
| 認証と認可 | 予約した受ける側の project token。両方の登録と同意を、今の値でもう一度確かめる |
| 副作用 | あり。`receipt` を使い切る |
| 使う相手 | `corpus`、`volputas` |

要求は、操作の七項目、`receipt`、`requestBinding`、`risk` (`important`)、`byteLength`。`contentDigest` と `byteLength` は、
受け取った本文から自分で計算する。応答 (200) は `service.delegation.consume` と同じ形で、`expiresAt` は予約の期限。

| status | 条件 | 復旧 |
|---|---|---|
| 401 | 受け取りの間に、渡す側のログインが終わった | 受け取った本文を捨てる |
| 403 | 予約が無い、期限切れ、使用済み、本文か要求が予約と違う、設定か同意が変わった | 受け取った本文を捨てる。渡す側から新しい券でやり直す |

形の合った要求なら、断られても `receipt` は消える。

| 入力 | 期待結果 |
|---|---|
| 予約と同じ本文 | 200 |
| 1 バイト少ない `byteLength` | 403。正しい値での送り直しも 403 |

### service.upload.cancel

受け取りをやめて、予約を消す。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/service/cancel-upload` |
| 認証と認可 | 予約した受ける側の project token |
| 副作用 | あり。`receipt` を消す |
| 使う相手 | `corpus`、`volputas` |

要求は `receipt` と `requestBinding` だけ。応答 (200) は `cancelled: true`。予約が無い、使用済み、期限切れなら 403。
取り消せなくても、予約は期限で消える。

| 入力 | 期待結果 |
|---|---|
| 有効な予約 | 200。その後の `finalize-upload` は 403 |
| 終わった予約 | 403 |

## 本人の情報

Cernere が持つ本人の情報を、`authorize` で受けた `permit` と引き換えに読み書きする。`consume` は別に呼ばない。
この口が内側で `permit` を使い切り、すぐに実行する。対象は常にそのログインの本人で、ほかの利用者は指定できない。

要求は次の五項目。すべて必須。

| 項目 | 型 | 値域 |
|---|---|---|
| `projectToken`、`sessionBinding` | 文字列 | セッションの証明 |
| `requestId` | 文字列 | `authorize` と同じ UUID |
| `permit` | 文字列 | 43 文字 |
| `payload` | 文字列 | JSON を文字列にしたもの。4096 文字まで。`authorize` の `contentDigest` は、この文字列の SHA-256 にする |

`authorize` には、次の `action` と `resource` を渡す。project の登録の `risk` も表と同じでなければ 403 になる。

| 口 | `action` | `resource` | `risk` |
|---|---|---|---|
| `identity-organizations` | `identity.organizations.read` | `self:organizations` | `sensitive_read` |
| `identity-face-consent-status` | `identity.face-consent.read` | `self:face-consent` | `sensitive_read` |
| `identity-face-consent-create` | `identity.face-consent.create` | `self:face-consent` | `important` |
| `identity-face-consent-revoke` | `identity.face-consent.revoke` | `self:face-consent` | `important` |

応答 (200) は `requestId`、`risk`、`data`。四つとも、使う相手は `corpus`。共通の拒否に加えて、`payload` の誤りは 400
(券は残る)、権限か明示の同意が無いか、券が使えないときは 403。書く口で応答を受け取れなかったときは送り直さず、
`service.identity.face-consent-status` で結果を確かめる。

### service.identity.organizations

本人が所属する組織の一覧を読む。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/service/identity-organizations` |
| 副作用 | あり。券を使い切る |

`payload` は `{}`。`data` は `items` の配列で、要素は `id`、`name`、`role`。所属が 1000 件を超えると
503、`identity_result_capacity` で、一部だけを返さない。

| 入力 | 期待結果 |
|---|---|
| `payload` が `{}` | 200 |
| `payload` にほかの利用者の ID を書く | 400 |
| 使い終わった `permit` | 403 |

### service.identity.face-consent-status

本人の、有効な顔認証の同意を読む。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/service/identity-face-consent-status` |
| 副作用 | あり。券を使い切る。同意から 365 日を過ぎた本人の同意を失効にし、失効の指示を積む |

`payload` は `{}`。`data` は [`identity.face-consent.status`](./identity-data.md#identityface-consentstatus) の応答と同じ。固有の拒否は無い。

| 入力 | 期待結果 |
|---|---|
| 有効な同意がある | 200。`items` に施設ごとの同意 |
| 同意が無い | 200、`items: []` |

### service.identity.face-consent-create

本人の顔認証の同意を記録する。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/service/identity-face-consent-create` |
| 副作用 | あり。同意を書くか、同じ版の同意の日時を更新する。監査の記録を残す |

`payload` は [`identity.face-consent.create`](./identity-data.md#identityface-consentcreate) の要求と同じ二項目で、固有の拒否も同じ。
`data` は `consentId`、`at`、`facilityId`、`policyVersion`。

| 入力 | 期待結果 |
|---|---|
| 今の版と、所属する施設 | 200 |
| 古い版 | 409、`error` は `current_policy_consent_required`。券は使用済み |
| 所属していない施設 | 403 |

### service.identity.face-consent-revoke

本人の顔認証の同意を取り下げる。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/service/identity-face-consent-revoke` |
| 副作用 | あり。同意を失効にし、施設ごとに失効の指示を積む。監査の記録を残す |

`payload` は `{}` (すべての施設) か `{"facilityId": <UUID>}`。`data` は
[`identity.face-consent.withdraw`](./identity-data.md#identityface-consentwithdraw) の応答と同じ。固有の拒否は無い。

| 入力 | 期待結果 |
|---|---|
| 施設を指定 | 200。その施設の同意だけが失効する |
| `{}` | 200。同意の記録のあるすべての施設が対象 |
