---
title: 端末のセッションの API
type: interface
service: cernere
domain: authentication
status: implemented
---

# 端末のセッションの API

ブラウザーが、読み出せない Cookie でログインを続けるための口を定める。Cookie は
[`passkey.login-finish`](passkey.md#passkeylogin-finish) に `deviceSession: true` を付けたときに発行され、30 日で切れる。
サービスへのログインで使う端末の鍵 ([`passkey.device-proof-begin`](passkey.md#passkeydevice-proof-begin)) は別のもので、
ここの口では使えない。

## 共通の決まり

実装: `native/src/app/device.cpp`

- 答え方はすべて `単発`、`waitMs` は 1000。どの応答にも `Cache-Control: no-store` が付く。
- 共通の拒否は [README](README.md#共通の拒否) にある。要求の本文は読まない。
- Cookie の名前は `__Host-cernere-device`。開発の配備で localhost のときだけ `cernere-device-dev` になる。
  `HttpOnly`、`SameSite=Strict`、`Path=/` で、開発の localhost を除いて `Secure` も付く。

## 続けると終わる

実装: `native/src/app/device.cpp`

### device.session

Cookie を新しいものに替え、access token を受け取る。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/device/session` |
| 認証と認可 | 端末の Cookie。`Origin` が登録した画面であること |
| 副作用 | あり。Cookie の値を替え、最後に使った時刻を記録する |
| 使う相手 | `browser`。端末の Cookie でログインした画面だけ。今の画面に、この Cookie を発行させる所は無い |
| 回数の上限 | 接続元ごとに 60 秒で 60 回 |

要求は、ヘッダー `X-Cernere-Rotation-Id` (UUID) だけ。画面が一回の取り直しごとに作り、応答を受け取れるまで同じ値を使う。

成功は `{ accessToken, deviceId, expiresAt }` と、新しい Cookie。`expiresAt` は端末のログインが切れる時刻で、取り直しても延びない。

値を替えるのは、前の取り替えから 30 秒以上たったときだけとする。取り替えた後の 30 秒は、前の Cookie でも、同じ
`X-Cernere-Rotation-Id` なら同じ新しい Cookie を返す。応答を失っても、同じ値で送り直せる。

| status | `code` | 条件 | 復旧 |
|---|---|---|---|
| 401 | `DEVICE_CREDENTIAL_MISSING` | Cookie が無い、形が違う | パスキーでログインする |
| 401 | `DEVICE_CREDENTIAL_INVALID` | 知らない Cookie | 同じ。Cookie は消える |
| 401 | `DEVICE_CREDENTIAL_REVOKED`、`DEVICE_CREDENTIAL_EXPIRED` | 失効した、30 日を過ぎた | 同じ。Cookie は消える |
| 401 | `PASSKEY_REQUIRED` | パスキーや設定が変わった、古い Cookie が使われた | 同じ。Cookie は消える |
| 409 | `DEVICE_ROTATION_CONFLICT` | 前の Cookie が、違う `X-Cernere-Rotation-Id` で届いた | 少し待って送り直す。新しい Cookie が届いていれば成功する |
| 403 | なし (`Origin header is required`、`Origin is not allowed`) | 登録した画面からでない | 正しい画面から使う |

端末のセッションが無効な配備では 503 になる。

| 入力・状況 | 期待結果 |
|---|---|
| 取り直した直後に、前の Cookie と同じ `X-Cernere-Rotation-Id` で送り直す | 200。同じ新しい Cookie |
| 取り直した直後に、前の Cookie と違う `X-Cernere-Rotation-Id` で送る | 409 |
| 取り直して 30 秒を過ぎてから、前の Cookie で送る | 401 `PASSKEY_REQUIRED` |

### device.logout

この端末のログインを終える。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/device/logout` |
| 認証と認可 | 端末の Cookie。`Origin` が登録した画面であること |
| 副作用 | あり。端末の資格を失効させ、Cookie を消す |
| 使う相手 | `browser`。端末の Cookie でログインした画面だけ。今の画面に、この Cookie を発行させる所は無い |

要求は無い。成功は `{ ok: true }`。Cookie が無くても、無効でも、機能が無効な配備でも、同じ応答を返す。何度呼んでもよい。

固有の拒否は、`device.session` と同じ 403 の `Origin` の 2 つ。

| 入力・状況 | 期待結果 |
|---|---|
| Cookie なしで呼ぶ | 200。Cookie を消すヘッダーが付く |
| `Origin` なしで呼ぶ | 403 |

## 端末の一覧と失効

実装: `native/src/app/device.cpp`

### device.list

自分の端末の一覧を読む。

| 項目 | 内容 |
|---|---|
| 口 | `POST /api/auth/device/list` |
| 認証と認可 | 利用者の Bearer。自分の分だけ |
| 副作用 | なし |
| 使う相手 | 無し。今の画面は WebSocket の `device_session.list` を使う |

要求は無い。成功は `{ devices: [{ deviceId, clientKind, createdAt, lastUsedAt, expiresAt }] }`。失効したものと期限切れは
入らない。サービスへのログインで登録した端末も含む。

### device.revoke

`POST /api/auth/device/revoke` は使えない。Bearer を見ずに、いつも 403 で
`Use an authenticated device_session WebSocket command` を返す。副作用は無く、使う相手も無い。
端末の失効は、WebSocket の `device_session.revoke` で行う。

### device.revoke-all

`POST /api/auth/device/revoke-all` も使えない。応答は `device.revoke` と同じで、代わりは WebSocket の
`device_session.revoke_all` になる。

| 入力・状況 | 期待結果 |
|---|---|
| 正しい Bearer で `device.revoke` を呼ぶ | 403。端末は残る |
| 失効した端末がある利用者が `device.list` を呼ぶ | 失効した端末は入らない |
