---
title: 会場の受付端末と確認の API
type: interface
service: cernere
domain: authentication
status: implemented
---

# 会場の受付端末と確認の API

会場の受付端末 (Ostiarius) が署名した確認を受け取り、ログインと新規登録に使う口を定める。
考え方、署名の形、確かめる順は、[MFA の仕様の SPEC-MFA-ONSITE](../feature/mfa-authenticator.md#spec-mfa-onsite) と
[会場限定の新規登録](../feature/venue-network-registration.md)にある。

## 共通の決まり

- 答え方はすべて `単発`、`waitMs` は 1000。受付端末へは画面が直接つなぐので、Cernere が受付端末を待つことは無い。
- どの応答にも `Cache-Control: no-store` が付く。共通の拒否は [README](README.md#共通の拒否) にある。
- 途中の思わぬ失敗は 503 にまとめる。
- 本文の上限は、`composite-onsite.*` が 4096 バイト、受付端末の確認と `venue-registration.*` と `onsite-kiosk.register` が
  8192 バイト、ほかは 1024 バイト。超えると 400 になる。`composite-onsite.*` だけは 413 になる。
- 回数の上限は次のとおり。会場では多くの端末が一つの接続元に見えるので、画面と受付端末の要求が同じ枠に入る。

| 枠 | 上限 | 数える口 |
|---|---|---|
| 確認 | 接続元ごとに 60 秒で 120 回 | `composite-onsite.*`、`onsite-mfa.attest`、`onsite-kiosk.*` |
| 登録 | 接続元ごとに 60 秒で 120 回 | `venue-registration.*` |

## 会場でのログイン

実装: `native/src/app/service.cpp`、`native/src/app/mfa.cpp`

Cernere にログイン済みの人が、会場で本人を確かめてから GLab にログインする。使えるのは、会場の確認を設定した `glab` だけ。

3 つの口の要求は同じ項目を持つ。begin と finish には同じ値を送る。知らない項目があれば 400。

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `client_id` | 文字列 | 必須 | 512 バイトまで |
| `target` | URL | 必須 | project に登録した origin の URL。2048 バイトまで |
| `targetMode` | 文字列 | 必須 | `redirect` か `post_message` |
| `state` | 文字列 | 必須 | 32〜512 文字の英数字と `_`、`-` |
| `code_challenge` | 文字列 | 必須 | S256 の値 (43 文字) |
| `mfaToken` | 文字列 | finish で必須 | begin の値。128 バイトまで |

認証と認可は、3 つとも利用者の Bearer と、Cernere の画面の `Origin` を求める。使う相手は `browser`。

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 401 | `Invalid Composite destination` | project が無い、止まっている、`target` が未登録 | 登録を確かめる |
| 403 | `Invalid Composite origin` | Cernere の画面からでない | Cernere の画面から使う |
| 403 | `Onsite login is unavailable for this service`、`Onsite login is not enabled for this service` | `glab` でない、設定していない (begin と finish) | ふつうにログインする |

### composite-onsite.available

会場でのログインを出すかどうかを見る。

口は `POST /api/auth/composite-onsite/available`。副作用は、回数を数えることだけ。
成功は `{ available }`。`glab` でない project には `false` を返す。

### composite-onsite.begin

確認を始め、受付端末へ渡す値を受け取る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/composite-onsite/begin` |
| 副作用 | あり。要求に結び付けた `mfaToken` と `nonce` を 300 秒置く |
| 回数の上限 | 利用者ごとに 900 秒で 10 回 |

成功は `{ mfaToken, nonce, expiresAt, kiosks: [{ lanId, placeId, lanUrl, label }] }`。画面は `nonce` だけを、選んだ受付端末へ送る。
`nonce` を送る先は、`lanUrl` の下の `api/mfa/onsite/sessions`。`mfaToken` は送らない。

固有の拒否は、使える受付端末が無いときの 503 と、[サービスを使う許可](passkey.md#passkeycomposite-login-finish)が無いときの 403
(`approval_required` など)。

### composite-onsite.finish

確認が届いたかを見て、届いていれば `authCode` を受け取る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/composite-onsite/finish` |
| 副作用 | あり。確認が届いていれば `mfaToken` を使い切り、`authCode` を 60 秒置く |
| 回数の上限 | `mfaToken` ごとに 300 秒で 300 回 |

成功は 200 で、次のどれか。

| 応答 | 意味 | 次にすること |
|---|---|---|
| `{ pending: true }` | 受付端末の確認がまだ届いていない | 同じ要求を送り直す |
| `{ authCode }` | 終わった | サービスへ渡す |
| `{ code: "consent_required", error, consentRequired: true, consentUrl }` | サービスの権限の確認が要る | `consentUrl` を開く。ほかのログインの口と違い、403 ではなく 200 で返る |

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 401 | `MFA challenge …` で始まるもの | 無い、期限切れ、使用済み、begin と値か access token が違う | begin からやり直す |
| 401 | `Onsite verification is invalid` | 受付端末が止められた、登録が変わった | 別の受付端末で begin から |
| 403 | `Onsite login no longer matches the current service policy` | 途中で project の設定が変わった。`mfaToken` は使い切っている | begin からやり直す |
| 409 | `Authentication settings changed. Start again.` | 途中で本人の設定が変わった | begin からやり直す |

| 入力・状況 | 期待結果 |
|---|---|
| begin の直後に finish を呼ぶ | 200 `{ pending: true }`。`mfaToken` は残る |
| begin と違う `state` で finish を呼ぶ | 401 |
| `authCode` を受け取った後、同じ `mfaToken` でもう一度呼ぶ | 401 |

## 受付端末からの確認

実装: `native/src/app/onsite.cpp`、`native/src/app/mfa.cpp`

受付端末の gateway が、署名した確認を送る。二つの口は、許す範囲の名前と `purpose` だけが違う。

| 名前 | 口 | 認証と認可 | 副作用 |
|---|---|---|---|
| [`onsite-mfa.attest`](#onsite-mfaattest) | `POST /api/mfa/onsite/attestations` | project のトークンと `onsite-mfa:submit` | あり。`nonce` を使用済みにし、確認の結果を置く |
| [`venue-registration.attest`](#venue-registrationattest) | `POST /api/auth/venue-registration/attestations` | project のトークンと `venue-registration:submit` | あり。登録の確認を済みにする |

要求は `attestation` だけ。`<本文の base64url>.<Ed25519 の署名の base64url>` で、4096 文字まで。成功は `{ accepted: true }`。

確かめるのは次の順で、先に当たったものを返す。値はどれも `error` に入り、`code` は付かない。

| 順 | status | `error` | 条件 |
|---|---|---|---|
| 1 | 400 | `invalid_format` | 形が違う、知らない項目がある |
| 2 | 401 | `unknown_kiosk`、`revoked_kiosk`、`invalid_signature` | 受付端末が未登録、失効、署名が合わない |
| 3 | 403 | `purpose_mismatch` | `purpose` がこの口のものでない |
| 4 | 404、409 | `nonce_unknown`、`nonce_used` | 無い、期限切れ、使用済み |
| 5 | 403 | `subject_mismatch` | 本人が違う。登録では `sub` を null にする |
| 6 | 400 | `stale` | `issuedAt` が今から 120 秒を超えて離れている |
| 7 | 403 | `assurance_insufficient` | 確かめ方が、求める強さに足りない |
| 8 | 403 | `place_not_allowed` | 受付端末の場所と違う、許していない場所 |

どれも送り直しでは直らない。画面で始めからやり直し、新しい `nonce` で送る。例外は `stale` で、時計を合わせる。
応答を受け取れずに送り直し、`nonce_used` が返ったときは、前の要求が受け付けられていることがある。画面の側で結果を見る。

### onsite-mfa.attest

本人を確かめた結果を送る。使う相手は `ostiarius`。

上の表の後に、409 `mfa_revision_changed` (本人の設定が途中で変わった) を返すことがある。
受け付けても、ログインはまだ終わらない。画面が `composite-onsite.finish` か、元の要求を送り直して終える。

### venue-registration.attest

会場の中からの登録だと知らせる。使う相手は `ostiarius`。

`method` は `lan`、`assurance` は `network` でなければならない。上の表の後に、403 `organization_unknown`
(受付端末の場所に当たる組織が無い) を返すことがある。

| 入力・状況 | 期待結果 |
|---|---|
| `purpose` が `mfa` の確認を、登録の口へ送る | 403 `purpose_mismatch`。`nonce` は残る |
| 同じ確認を 2 回送る | 2 回目は 409 `nonce_used` |
| 範囲を宣言していない project のトークンで送る | 403 `Scope … is required` |

## 会場での新規登録

実装: `native/src/app/onsite.cpp`

### venue-registration.start

登録の前に、会場に居ることの確認を始める。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/venue-registration/start` |
| 認証と認可 | 不要 |
| 副作用 | あり。確認の記録を 5 分置く |
| 使う相手 | `browser` |
| 回数の上限 | 600 秒で、接続元ごとに 60 回、近い接続元の範囲ごとに 300 回。共通の「登録」の枠にも入る |

要求は `{}`。成功は `{ challengeId, nonce, expiresAt, kiosks: [{ lanId, placeId, lanUrl, label }] }`。画面は `nonce` だけを、
`lanUrl` の下の `api/venue-registration/sessions` へ送る。

固有の拒否: 使える受付端末が無ければ 503。会場の外からの登録に進む。

### venue-registration.status

確認が済んだかを見る。

| 項目 | 内容 |
|---|---|
| 口 | `GET /api/auth/venue-registration/status?challengeId=` |
| 認証と認可 | 不要。`challengeId` が鍵になる |
| 副作用 | なし |
| 使う相手 | `browser` (2 秒ごと) |

成功は `{ state }`。`pending` (待っている)、`verified` (済んだ)、`expired` (無い、期限切れ、使用済み) のどれか。
`verified` になったら、`challengeId` を [`passkey.signup-finish`](passkey.md#passkeysignup-finish) の `venueChallengeId` に入れる。

| 入力・状況 | 期待結果 |
|---|---|
| 始めてから 5 分を過ぎた `challengeId` | `expired` |
| 登録に使った `challengeId` | `expired` |
| UUID でない `challengeId` | 400 |

## 受付端末の登録

実装: `native/src/app/onsite.cpp`

受付端末の公開鍵を管理する。3 つとも、認証と認可は管理者の Bearer で、アカウントが利用できる状態であること。
操作の[証明](passkey.md#本人の操作の確認)は求めない。使う相手は `browser`。

返す受付端末は `{ lanId, placeId, publicKeyPem, lanUrl, label, status, createdAt, updatedAt, revokedAt }`。`status` は `active` か
`revoked`。`label` と `revokedAt` は null のことがある。

### onsite-kiosk.list

受付端末の一覧を読む。口は `GET /api/admin/onsite-kiosks`。副作用は無い。成功は `{ kiosks: [...] }` で、失効したものも入る。

### onsite-kiosk.register

受付端末を登録する。同じ `lanId` があれば、公開鍵と場所を含めて書き換える。

口は `POST /api/admin/onsite-kiosks`。副作用はあり、監査のログにも残す。

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `lanId`、`placeId` | 文字列 | 必須 | 1〜128 文字の英数字と `.`、`_`、`:`、`-` |
| `publicKeyPem` | 文字列 | 必須 | Ed25519 の公開鍵 (SPKI の PEM)。4096 文字まで |
| `lanUrl` | URL | 必須 | `https`。利用者名、パスワード、query、fragment を含まない。2048 文字まで |
| `label` | 文字列 | 任意 | 1〜128 文字。書き換えで省くと消える |

成功は `{ kiosk }`。新規登録の確認に使うなら、`placeId` を組織の ID (UUID) にする。

固有の拒否: 409 `This lanId is revoked. Register the kiosk under a new lanId.`。新しい `lanId` で登録する。

### onsite-kiosk.revoke

受付端末を失効させる。元には戻せない。

口は `POST /api/admin/onsite-kiosks/:lanId/revoke`。`lanId` は URL の書き方に直して入れ、本文は空か `{}`。副作用はあり、監査のログにも残す。
成功は `{ kiosk }`。何度呼んでもよく、`revokedAt` は初めの時刻のまま残る。

固有の拒否: 404 `Onsite kiosk not found`。

| 入力・状況 | 期待結果 |
|---|---|
| 失効した `lanId` で登録する | 409 |
| 失効した受付端末が確認を送る | 401 `revoked_kiosk` |
| 管理者でない人が一覧を読む | 403 |
