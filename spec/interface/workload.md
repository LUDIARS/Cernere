---
title: workload の認証の API
type: interface
service: cernere
domain: workload-authority
status: implemented
---

# workload の認証の API

拠点のプロセスどうしが、操作を一つだけ許す短い token を受け取り、確かめるための口を定める。
主体、鍵、許可の意味と、登録と失効の手順は [workload 認証局](../feature/workload-authority.md) が正本である。

実装: `native/src/app/workload.cpp`、`native/src/app/workload_listener.cpp`

## 待受

| 待受 | 動き |
|---|---|
| workload の TLS の待受 (一般の待受と別のポート) | 下の二つの口だけを受ける。ほかの path と method は 404 |
| 一般の平文の待受 | 二つの口への `POST` を、内容を見ずに `403`、`Workload endpoints require TLS` で断る |

TLS の待受は、証明書、鍵、ポートの三つを設定したときだけ開く。二つの口に共通する決まりは次のとおり。

- `単発` で、データベースと Redis と資格の照合だけで答える。
- `Content-Type` は `application/json`。違えば 400、`JSON is required`。
- 本文は 16 KiB、ヘッダは 8 KiB まで。超えると 400 と 431 で答えて接続を閉じる。TLS は 1.2 以上。
- 知らない項目があれば 400。応答は `Cache-Control: no-store`。
- 同時の接続は 256 まで。超えた接続は、応答を返さずに閉じる。
- 拒否の本文は `error` だけ。データベースなどの障害は、原因を出さずに 503、`Workload authority unavailable`。

回数の上限は、口と接続元ごとに 60 秒に 120 回。接続元は IPv4 ならアドレス、IPv6 なら先頭 64 ビットで数える。

## token

### workload.token.issue

呼ぶ側のプロセスが、宛先と操作を決めて 60 秒の token を受け取る。

| 項目 | 内容 |
|---|---|
| 口 | TLS の待受の `POST /api/workload/token` |
| 認証と認可 | 本文の workload の資格。主体、宛先、操作、対象が完全に一致する許可が、管理者によって登録されていること |
| 副作用 | あり。token のハッシュと期限を書く |
| 使う相手 | `excubitor` |

| 要求 | 型 | 必須 | 値域 |
|---|---|---|---|
| `client_id` | 文字列 | 必須 | UUID |
| `client_secret` | 文字列 | 必須 | 32〜72 文字 |
| `audience` | 文字列 | 必須 | 宛先の主体。`拠点/名前` の形で、小文字と数字と `. _ -`、128 文字まで |
| `action` | 文字列 | 必須 | 1〜128 文字 |
| `resource` | 文字列 | 必須 | 1〜256 文字 |

応答 (200) は `access_token` だけ。`wk1.` に 43 文字が続く、中身を読めない値である。使い切りではなく、60 秒の間は
何度でも確かめられる。応答を受け取れなければ、もう一度発行してよい。

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 401 | `Invalid workload credentials` | 資格が違うか、主体が失効している | 管理者に登録を確かめる |
| 403 | `Workload grant unavailable` | 許可が無いか、許可、鍵、宛先のどれかが失効している | 管理者が許可を登録する |

| 入力 | 期待結果 |
|---|---|
| 登録された許可と同じ内容 | 200 |
| 許可に無い `resource` | 403。token は作られない |
| 平文の待受への同じ要求 | 403、`Workload endpoints require TLS` |

### workload.token.introspect

受けた側のプロセスが、届いた token が今も有効かと、許された操作を確かめる。

| 項目 | 内容 |
|---|---|
| 口 | TLS の待受の `POST /api/workload/introspect` |
| 認証と認可 | 本文の、受けた側自身の資格。`audience` は自分の主体の ID |
| 副作用 | なし |
| 使う相手 | `excubitor` |

| 要求 | 型 | 必須 | 値域 |
|---|---|---|---|
| `client_id`、`client_secret`、`audience` | 文字列 | 必須 | `workload.token.issue` と同じ形 |
| `token` | 文字列 | 必須 | 1〜8192 文字 |

応答 (200) は、有効なら `active: true` と `claims`、そうでなければ `active: false` だけ。無効の理由は返さない。

| `claims` の項目 | 型 | 内容 |
|---|---|---|
| `kind` | 文字列 | `workload` |
| `sub`、`aud` | 文字列 | 呼んだ側と受けた側の主体 |
| `iat`、`exp` | 文字列 | 発行と期限 (ISO 8601)。差は 60 秒 |
| `jti` | 文字列 | token の番号 |
| `cnf.public_key` | 文字列 | 呼んだ側の公開鍵 (PEM)。要求の署名を確かめるために使う |
| `grants` | 配列 | 要素は一つ。`action`、`resource`、`action` が `vault` のときだけ `keys` |

失効はすぐに効くので、結果をためずに要求ごとに確かめる。

| status | `error` | 条件 | 復旧 |
|---|---|---|---|
| 401 | `Invalid workload credentials` | 資格が違うか、`audience` が自分の主体でない | 設定を確かめる |

| 入力 | 期待結果 |
|---|---|
| 自分宛ての、期限内の token | 200、`active: true` |
| 許可を失効にした後の同じ token | 200、`active: false` |
| ほかの主体宛ての token | 200、`active: false` |
