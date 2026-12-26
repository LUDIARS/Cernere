---
title: 会場に渡す名簿と顔認証の同意の API
type: interface
service: cernere
domain: authentication
status: implemented
---

# 会場に渡す名簿と顔認証の同意の API

会場の受付端末が、施設の名簿と公開鍵を受け取り、顔認証の同意の記録と失効の指示をやり取りする口を定める。
考え方、同意の版、失効の理由の意味は [顔認証の同意記録と失効指示](../feature/face-consent-and-revocation.md) が正本である。
顔の特徴と写真は、どの口にも現れない。

- すべて `単発` で、データベースだけで答える。応答は `Cache-Control: no-store`。
- 共通の拒否は [README](./README.md#共通の拒否) にある。回数の上限はどの口にも無い。
- project の token で呼べる口は、[サービス間の接続](service-link.md#service-linkcommand)からも同じ結果で頼める。
- `facilityId` は組織の ID (UUID)。日時は ISO 8601 の文字列で、数値 (エポックからのミリ秒) ではない。

実装: `native/src/app/identity.cpp`

## 認証の三つの形

| 形 | 通るもの | 使う口 |
|---|---|---|
| project の宣言 | その scope を `service_scopes` に宣言した project の token か、管理者の access token | `identity.roster.list`、`identity.passkeys.export` |
| project か道具の scope | その scope を `service_scopes` に宣言した project の token、その scope を持つ有効な tool client の token、管理者の access token のどれか | `identity.face-consent.list`、`identity.face-consent.revoke`、`identity.face-revocations.list` |
| 本人 | 利用者の access token | `identity.face-consent.status`、`create`、`withdraw` |

## 施設の名簿と公開鍵

### identity.roster.list

施設に所属する人の一覧を、名前を伏せた手がかりで受け取る。

| 項目 | 内容 |
|---|---|
| 口 | `GET /api/identity/roster` |
| 認証と認可 | project の宣言。scope は `identity-roster:read` |
| 副作用 | なし |
| 使う相手 | `ostiarius` |

要求は query の `facilityId` だけで、必須。ほかの query があれば 400。

応答 (200) は `users` の配列で、要素は `userId`、`hint` (表示名の頭文字と、ID の最後の 2 文字。`A.M. / 3f` の形)、
`roles` (この施設での役割一つ)。無い施設でも空の配列になる。

| 入力 | 期待結果 |
|---|---|
| 宣言のある project の token | 200。表示名の全体は入らない |
| 宣言の無い project の token | 403 |
| `facilityId` が無い | 400 |

### identity.passkeys.export

会場が、Cernere につながらない間もパスキーを確かめられるように、所属者の公開鍵を渡す。

| 項目 | 内容 |
|---|---|
| 口 | `GET /api/auth/passkey/export` |
| 認証と認可 | project の宣言。scope は `passkey:export` |
| 副作用 | なし |
| 使う相手 | `ostiarius` |

要求は query の `facilityId` で、必須。全施設の分をまとめて渡す口は無い。

| 応答 (200) | 型 | 内容 |
|---|---|---|
| `facilityId` | 文字列 | 応答が、この施設の全部であることの印 |
| `credentials[].userId` | 文字列 | アカウント自身の ID |
| `credentials[].credentialId`、`publicKey` | 文字列 | パスキーの ID (base64url) と公開鍵 (COSE の base64) |
| `credentials[].counter` | 整数 | 署名の回数 |
| `credentials[].transports`、`roles`、`facilityIds` | 文字列の配列 | 認証器の種類、この施設での役割、この施設の ID |

失効した鍵と、所属していない人の鍵は入らない。前の回にあって今回無い鍵は、失効したか、所属が外れたものである。

| status | 条件 | 復旧 |
|---|---|---|
| 404 | 施設が無い | 設定を確かめる。手元の控えは消さない |

| 入力 | 期待結果 |
|---|---|
| 所属者のいる施設 | 200。その施設の有効な鍵だけ |
| `facilityId` が無い、または UUID でない | 400 |
| 所属者のいない施設 | 200、`credentials: []` |

## 本人の同意

### identity.face-consent.policy

同意の画面に出す、今の版と文面を読む。

| 項目 | 内容 |
|---|---|
| 口 | `GET /api/identity/face-consent/policy` |
| 認証と認可 | なし |
| 副作用 | なし |
| 使う相手 | 公開リポに、呼ぶコードは見つからない |

応答 (200) は `version` (今の版)、`text` (文面)、`policies` (古い版も含む配列。要素は `version`、`text`、`requiredFor`、`deprecated`)。
固有の拒否は無い。

| 入力 | 期待結果 |
|---|---|
| 要求 | 200。`version` は `face-local-v1` |

### identity.face-consent.status

本人の、有効な同意を読む。

| 項目 | 内容 |
|---|---|
| 口 | `GET /api/identity/face-consent/status` |
| 認証と認可 | 本人 |
| 副作用 | あり。同意から 365 日を過ぎた本人の同意を失効にし、失効の指示 (`consent_expired`) を積む |
| 使う相手 | `browser` (Cernere の画面) |

応答 (200) は `items` の配列で、要素は `facilityId`、`consentId`、`policyVersion`、`at`、
`reconsentRequired` (古い版への同意か)。固有の拒否は無い。

| 入力 | 期待結果 |
|---|---|
| 有効な同意が一つ | 200。`items` は 1 件 |
| 取り下げた後 | 200、`items: []` |
| tool client の token | 401 |

### identity.face-consent.create

本人が、施設での顔認証に同意する。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/identity/face-consent` |
| 認証と認可 | 本人。その施設に所属していること。ほかの資格で代わりに記録することはできない |
| 副作用 | あり。同意を書き、監査の記録を残す。古い版の同意は、失効の指示を積まずに置き換える |
| 使う相手 | `ostiarius` (本人の access token で呼ぶ) |

要求は `policyVersion` (1〜128 文字) と `facilityId` で、どちらも文字列、必須。ほかの項目があれば 400。
応答 (201) は `consentId` と `at`。同じ版への同意をもう一度送ると、`consentId` はそのままで `at` だけを更新する。

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 409 | `current_policy_consent_required` | `policyVersion` が今の版でない | `identity.face-consent.policy` の版と文面で、同意を取り直す |
| 403 | 文言だけ | 本人がその施設に所属していない | 所属を登録する |

| 入力 | 期待結果 |
|---|---|
| 所属する施設と今の版 | 201 |
| 古い版 | 409 |
| 所属していない施設 | 403 |

### identity.face-consent.withdraw

本人が同意を取り下げる。

| 項目 | 内容 |
|---|---|
| 口 | `DELETE /api/identity/face-consent` |
| 認証と認可 | 本人 |
| 副作用 | あり。同意を失効にし、施設ごとに失効の指示 (`withdrawn`) を積む。監査の記録を残す |
| 使う相手 | `browser` (Cernere の画面) |

要求は query の `facilityId` で、任意。省くと、同意の記録があるすべての施設が対象になる。
応答 (200) は `ok` (`true`)、`revoked` (失効にした同意の数)、`facilities` (指示を積んだ施設の配列)。
取り下げ済みでも 200 で、指示をもう一つ積む。送り直しても、会場の側の結果は変わらない。固有の拒否は無い。

| 入力 | 期待結果 |
|---|---|
| 有効な同意のある施設 | 200、`revoked: 1` |
| 取り下げ済みの施設 | 200、`revoked: 0` |

## 会場とのやり取り

### identity.face-consent.revoke

会場で登録を消したことを、Cernere の同意の記録へ反映する。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/identity/face-consent/revoke` |
| 認証と認可 | project か道具の scope。`face-consent:revoke` |
| 副作用 | あり。同意を失効にし、失効の指示を積む。立ち会った職員と、呼んだサービスか道具を、対象の人の操作の記録に残す |
| 使う相手 | `ostiarius` |

| 要求 | 型 | 必須 | 値域 |
|---|---|---|---|
| `userId` | 文字列 | 必須 | 対象の利用者 (UUID) |
| `facilityId` | 文字列 | 必須 | 施設 |
| `revokedBy` | 文字列 | 必須 | 立ち会った職員 (UUID) |
| `reason` | 文字列 | 任意 | `withdrawn` (省いたとき)、`left_facility`、`graduated`、`account_deleted`、`consent_expired`、`staff_invalidated` |

ほかの項目があれば 400。応答 (200) は `identity.face-consent.withdraw` と同じで、送り直してよい。

| status | 条件 | 復旧 |
|---|---|---|
| 400 | `reason` が表に無い | 表の理由に直す |
| 403 | `revokedBy` が、その施設の owner、admin、maintainer のどれでもない | 権限のある職員で送り直す |

| 入力 | 期待結果 |
|---|---|
| maintainer の職員が立ち会った取り下げ | 200、`revoked: 1` |
| `revokedBy` が一般の所属者 | 403 |
| 表に無い項目を足した本文 | 400 |

### identity.face-consent.list

施設の同意の記録をすべて受け取る。取り下げたものも含む。

| 項目 | 内容 |
|---|---|
| 口 | `GET /api/identity/face-consents` |
| 認証と認可 | project か道具の scope。`face-consent:read` |
| 副作用 | あり。この施設で 365 日を過ぎた同意を失効にし、失効の指示を積む。監査の記録を残す |
| 使う相手 | `ostiarius` |

要求は query の `facilityId` だけで、必須。応答 (200) は `consents` の配列 (同意の古い順) で、要素は `userId`、`consentId`、
`policyVersion`、`at`、`revokedAt` (取り下げていなければ null)。固有の拒否は無い。

| 入力 | 期待結果 |
|---|---|
| scope を宣言した project か、scope を持つ tool client の token | 200 |
| scope の無い token | 403 |

### identity.face-revocations.list

会場が消すべき登録の指示を受け取る。

| 項目 | 内容 |
|---|---|
| 口 | `GET /api/identity/face-revocations` |
| 認証と認可 | project か道具の scope。`face-revocation:read` |
| 副作用 | あり。30 日を過ぎた指示を消し、監査の記録を残す |
| 使う相手 | `ostiarius` |

| 要求 (query) | 型 | 必須 | 値域 |
|---|---|---|---|
| `facilityId` | 文字列 | 必須 | 施設 |
| `since` | 文字列 | 任意 | ISO 8601 の日時。64 文字まで。これより後の指示だけを返す |

応答 (200) は `revocations` の配列 (古い順) で、要素は `userId`、`facilityId`、`reason`、`at`。
`since` を 30 日より前にしても、30 日分までしか返さない。同じ指示が重なることがあるので、受け手は何度適用しても同じ結果にする。

| 入力 | 期待結果 |
|---|---|
| `since` なし | 200。30 日以内の指示 |
| `since` が ISO 8601 でない | 400 |
| scope の無い token | 403 |
