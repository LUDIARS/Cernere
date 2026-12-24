---
title: 二段階認証 (MFA) の設定の API
type: interface
service: cernere
domain: authentication
status: implemented
---

# 二段階認証 (MFA) の設定の API

利用者が、認証アプリの番号を使う二段階認証を設定する口を定める。設計の理由は
[MFA の仕様](../feature/mfa-authenticator.md)にある。ログインはパスキーだけなので、ここの番号でログインはできない。

## 共通の決まり

実装: `native/src/app/mfa.cpp`

- 答え方はすべて `単発`、`waitMs` は 1000。どの応答にも `Cache-Control: no-store` が付く。
- どの口も合わせて、接続元ごとに 60 秒で 60 回を上限とする (`mfa.verify` を除く)。
- 共通の拒否は [README](README.md#共通の拒否) にある。本文は `{ error }` だけで、`code` は付かない。データベースや鍵の失敗は 503。
- 要求は次の項目だけを受け付け、知らない項目は 400 にする。

| 項目 | 型 | 値域 |
|---|---|---|
| `mfaToken`、`managementToken` | 文字列 | 128 文字まで |
| `code` | 文字列 | 32 文字まで |
| `password` | 文字列 | 1024 文字まで |
| `method` | 文字列 | `totp` か `onsite` |

### 設定を変える順

1. `mfa.manage-begin` で本人を確かめ、`managementToken` を受け取る。番号も要るときは、先に `mfaToken` を受け取り、
   `mfa.manage-verify` で `managementToken` に替える。
2. `mfa.totp-setup` で鍵を受け取り、`mfa.totp-enable` で番号を確かめて有効にする。やめるときは `mfa.totp-disable` を呼ぶ。

`mfaToken` と `managementToken` は 300 秒で消え、受け取った時の access token でだけ使える。`managementToken` で変えられるのは 1 回。

次の拒否は、`mfaToken` か `managementToken` を使う口に共通とする。どれも `mfa.manage-begin` からやり直す。

| status | `error` | 条件 |
|---|---|---|
| 401 | `MFA challenge is invalid or expired` など `MFA challenge …` で始まるもの | 無い、期限切れ、使用済み、別の用途か別の access token |
| 403 | `MFA user mismatch` | 別の利用者のもの |
| 409 | `Authentication settings changed. Start again.` | 途中で設定が変わった |

## 状態と本人の確認

実装: `native/src/app/mfa.cpp`

### mfa.status

自分の設定を読む。

| 項目 | 内容 |
|---|---|
| 口 | `GET /api/auth/mfa/status` |
| 認証と認可 | 利用者の Bearer。自分の分だけ |
| 副作用 | なし |
| 使う相手 | `browser` |

成功は次のとおり。鍵や番号は含まない。

| 項目 | 型 | 内容 |
|---|---|---|
| `mfaEnabled`、`totpEnabled` | 真偽 | 二段階認証が有効か、認証アプリが登録済みか |
| `methods` | 文字列の配列 | 今使える方法。`totp` だけがあり得る |
| `hasPassword`、`hasPasskey` | 真偽 | パスワードが残っているか、パスキーを登録したことがあるか |
| `totpAvailable` | 真偽 | この配備で認証アプリを登録できるか |
| `hasPhone`、`phoneVerified` | 真偽 | 電話番号の記録 |
| `smsAvailable` | 真偽 | 常に `false` |

### mfa.manage-begin

設定を変える前に、本人を確かめる。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/mfa/manage/begin` |
| 認証と認可 | 利用者の Bearer。加えて、`mfa.manage` の[証明](passkey.md#本人の操作の確認)かパスワード |
| 副作用 | あり。証明を使い切り、300 秒の券を作る |
| 使う相手 | `browser` |
| 回数の上限 | パスワードは利用者ごとに 900 秒で 10 回。`mfaToken` の発行も 900 秒で 10 回。証明は数えない |

証明を `X-Cernere-Action-Proof` に付けるなら、要求は `{}`。付けないなら `password` を入れる。

| 場合 | 成功の応答 |
|---|---|
| 証明を付けた、または二段階認証が無効 | `{ managementToken }` |
| パスワードを使い、二段階認証が有効 | `{ mfaRequired: true, mfaToken, mfaMethods }` |

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 403 | `Re-enter your password or verify a registered passkey` | パスワードが違う、持っていない | パスキーで確かめる |
| 403 | `Action proof …` | 証明が無効 | 証明を取り直す |
| 503 | `No supported MFA factor is configured. …` (本番では決まった一文) | 有効だが、今使える方法が無い | パスキーで確かめる |

### mfa.manage-verify

番号を確かめ、`managementToken` を受け取る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/mfa/manage/verify` |
| 認証と認可 | 利用者の Bearer と `mfaToken` |
| 副作用 | あり。`mfaToken` と番号を使い切る |
| 使う相手 | `browser` |
| 回数の上限 | `mfaToken` ごとに 5 回、利用者ごとに 900 秒で 20 回 (`mfa.totp-enable`、`mfa.totp-disable` と合わせて数える) |

要求は `mfaToken`、`method` (`totp`)、`code` (6 桁)。成功は `{ managementToken }`。

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 401 | `Invalid or already used Authenticator code. Wait for the next code.` | 番号が違う、同じ番号を使った。前後 30 秒までは受け付ける | 次の番号を入れる。`mfaToken` は残る |
| 401 | `MFA method is not enabled` | 使えない `method` | `mfaMethods` から選ぶ |

| 入力・状況 | 期待結果 |
|---|---|
| 同じ番号で 2 回続けて確かめる | 2 回目は 401 |
| `mfaToken` を受け取った後に access token を取り直して確かめる | 401 |
| 知らない項目 `email` を付ける | 400 `Invalid MFA request` |

## 認証アプリ

実装: `native/src/app/mfa.cpp`

3 つとも、認証と認可は利用者の Bearer と `managementToken`、使う相手は `browser` とする。
有効と無効の切り替えが済むと、全端末の refresh の記録が消え、今の access token も使えなくなる。利用者はログインし直す。

| 名前 | 口 | 副作用 |
|---|---|---|
| [`mfa.totp-setup`](#mfatotp-setup) | `POST /api/auth/mfa/totp/setup` | あり。仮の鍵を、`managementToken` の期限まで置く |
| [`mfa.totp-enable`](#mfatotp-enable) | `POST /api/auth/mfa/totp/enable` | あり。鍵を保存して有効にし、ログインを失効させる |
| [`mfa.totp-disable`](#mfatotp-disable) | `POST /api/auth/mfa/totp/disable` | あり。鍵を消して無効にし、ログインを失効させる |

### mfa.totp-setup

認証アプリに入れる鍵を受け取る。

要求は `managementToken`。成功は `{ secret, provisioningUri }`。同じ `managementToken` で呼び直すと、同じ鍵を返す。

固有の拒否: 409 `Authenticator is already registered. Disable it before replacement.`。先に無効にする。

### mfa.totp-enable

番号を確かめ、認証アプリを有効にする。

要求は `managementToken` と `code` (6 桁)。成功は `{ updated: true }`。回数の上限は `mfa.manage-verify` と同じ。

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 401 | `Start Authenticator setup first` | 鍵を受け取っていない | `mfa.totp-setup` を呼ぶ |
| 401 | `Invalid Authenticator code` | 番号が違う | 番号を入れ直す。鍵と `managementToken` は残る |
| 409 | `MFA factor already has the requested state` | もう有効 | 状態を読み直す |

### mfa.totp-disable

認証アプリをやめる。

要求は `managementToken` だけ。成功は `{ updated: true }`。
固有の拒否: 409 `MFA factor already has the requested state` (もう無効)。

| 入力・状況 | 期待結果 |
|---|---|
| 鍵を受け取らずに有効にする | 401 `Start Authenticator setup first` |
| 有効にした `managementToken` で、続けて無効にする | 401 |
| 有効にした後、前の refresh token で取り直す | 401 |

## 会場での確認とログイン

実装: `native/src/app/mfa.cpp`

### mfa.onsite-start

会場の受付端末で本人を確かめるための、1 回だけの値を受け取る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/mfa/onsite/start` |
| 認証と認可 | 会場の確認を求める `mfaToken`。Bearer は要らない |
| 副作用 | あり。`nonce` を置き、前の `nonce` と、受け付け済みの確認の結果を消す |
| 使う相手 | 会場の確認を求める project のトークンを取る画面。公開リポに呼ぶ所は無い |
| 回数の上限 | `mfaToken` ごとに 300 秒で 10 回 |

要求は `mfaToken`。`POST /api/auth/project-token` が 403 の `onsite_mfa_required` と一緒に返すものを使う。
成功は `{ nonce, expiresAt, kiosks: [{ lanId, placeId, lanUrl, label }] }`。`label` は null のことがある。
画面は `nonce` だけを、選んだ受付端末へ送る。結果は [`onsite-mfa.attest`](onsite.md#onsite-mfaattest) で Cernere に届く。

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 401 | `MFA challenge is invalid or expired` | 無い、期限切れ | 元の要求からやり直す |
| 400 | `This MFA challenge does not use onsite verification` | 会場の確認の `mfaToken` でない | 元の要求の案内に従う |
| 503 | 本番では決まった一文 | 使える受付端末が無い | 管理者に登録を頼む |

### mfa.verify

`POST /api/auth/mfa/verify` は廃止した。要求の中身を見ずに、いつも 410 で
`{ error: "login_method_retired", method: "mfa", message }` を返す。副作用は無く、使う相手も無い。
[パスキーのログイン](passkey.md#ログイン)を使う。

| 入力・状況 | 期待結果 |
|---|---|
| `mfa.manage-begin` の `mfaToken` で `mfa.onsite-start` を呼ぶ | 400 |
| 2 回続けて `mfa.onsite-start` を呼ぶ | 1 回目の `nonce` は使えなくなる |
| `mfa.verify` に正しい番号を送る | 410 |
