---
title: サービス用の WebSocket /ws/project
type: interface
service: cernere
domain: project-definition
status: implemented
---

# サービス用の WebSocket `/ws/project`

登録済みのサービス (project) のサーバーが、Cernere と常時つないでおく接続を定める。接続そのものと、送れる操作の全部を書く。
画面は使わない。画面の接続は [ws-user.md](ws-user.md) にある。

ほかの二つの WebSocket を含む型の全体は [ws-protocol.md](ws-protocol.md)、接続の登録簿と管理画面への見え方は
[project-connection-registry.md](../feature/project-connection-registry.md) にある。

ここの操作は、[サービス間の接続](service-link.md#service-linkcommand)からも同じ結果で頼める。新しく組み込むサービスはそちらを使う。

どの操作も `単発` で、答えは要求ごとに一つだけ返る。外のサービスを待つのは `enterprise-session.login` の鍵の取り直しだけである。

## 接続

実装: `native/src/app/http_upgrade.cpp`、`ws_project_session.cpp`、`ws_channel.cpp`、`ws_inbox.cpp`、`project_registry.cpp`、
`project_dispatch.cpp`

### project-ws.connect

サービスのサーバーが、project token を渡して接続を開く。

| 項目 | 内容 |
|---|---|
| 口 | WebSocket `GET /ws/project` |
| 認証と認可 | [`auth.project.login`](service-auth.md#authprojectlogin) で受け取った project token。利用者の token は使えない |
| 副作用 | 同じプロセスの登録簿に載る。認証の記録に `project.ws.connect` を残す |
| 使う相手 | `actio`、`aedilis`、`concordia`、`ostiarius`、`schedula`、`tirocinium`、`volputas` |
| 回数の上限 | HTTP と合わせて 10000 本まで |

token の渡し方は次の二つ。両方あれば上を使う。

| 渡し方 | 注意 |
|---|---|
| `Sec-WebSocket-Protocol: bearer, <token>` | 応答には `bearer` だけを返し、token は返さない。新しく作る相手はこちらを使う |
| `?token=<token>` | URL に秘密が載る。途中の中継の記録に残りうる |

token は 16 KiB まで。署名と期限のほか、project が有効で、資格の世代が今と同じことを DB で確かめる。

開くと、最初に次を受け取る。

| 項目 | 型 | 内容 |
|---|---|---|
| `type` | 文字列 | `connected` |
| `connection_id` | 文字列 | `proj_` と UUID |
| `project_key` | 文字列 | この接続の project。以後の操作はすべてこの project のものになり、要求では変えられない |
| `client_id` | 文字列 | token の `client_id` |

| 拒否 (接続の前、HTTP) | 条件 | 復旧 |
|---|---|---|
| 401 `Invalid project token` | token が無い、合わない、期限切れ、または project が止まっている | token を取り直してから開く |
| 503 `Service unavailable` | DB に届かない、または止める途中 | token を捨てずに、時間を置いて開き直す |

受け入れケース: `bearer, <正しい token>` → `connected`。応答の subprotocol は `bearer` だけ ／ 利用者の access token → 401 ／ 資格を作り直す前の token → 401

### project-ws.ping

サーバーは 30 秒ごとに `{ "type":"ping", "ts":秒 }` を送る。相手は `{ "type":"pong", "ts":秒 }` を返す。

- `pong` の中身は見ない。応答も無い。ただし、**相手から何も届かないまま 120 秒たつと、番号の付いた close を送らずに切る。**
  要求を送らない時間があるなら、`pong` を返すこと。
- サーバーは WebSocket の制御フレームの ping を送らない。ライブラリの自動の返事だけでは、接続は保たれない。

受け入れケース: 開いてから 30 秒 → `ping` が一つ届く ／ `ts` の無い `pong` → 何も返らず、接続は続く

### project-ws.request

操作を一つ頼む。以下の操作はすべて、この形で送る。

| 要求の項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `type` | 文字列 | 必須 | `module_request` |
| `module`、`action` | 文字列 | 必須 | 空でない。各操作の「口」に書いた名前 |
| `payload` | object | 任意 | 省くか `null` なら `{}` |
| `request_id` | 任意の JSON | 任意 | そのまま応答に付けて返す。省くと応答にも付かない |

| 応答 | 形 |
|---|---|
| 成功 | `{ type:"module_response", request_id?, module, action, payload }` |
| 失敗 | `{ type:"error", request_id?, code:"command_error", message, module, action, error:{ code, retryable } }` |
| JSON として読めない | `{ type:"error", code:"invalid_message", message:"Failed to parse message" }`。接続は続く |

- 失敗の種類は `error.code`、時間を置けば通りうるかは `error.retryable` で見分ける。`message` では分けない。値の一覧は [ws-protocol.md](ws-protocol.md) にある。
  `retryable` は、副作用が起きていないことを保証しない。
- object でない、`type` が違う、`module` か `action` が空の要求は、黙って捨てる。呼ぶ側は必ず待ちの上限を持つ。
- 一つの接続の要求は、届いた順に一つずつ処理する。前の要求が長引けば、後の要求も待つ。
- 要求のたびに、token の期限と資格の世代を確かめ直す。

どの操作でも起こる失敗は次のとおり。各操作の表には、これと違うものだけを書く。

| `message` | 条件 | 復旧 |
|---|---|---|
| `Unknown command: <module>.<action> (project: <key>)` | 知らない操作 | 名前を直す |
| `Missing or invalid field: <項目>` | 必須の項目が無い、空、型が違う | 要求を直す |
| `Project not found` | project が止められた、または無い | 登録を確かめる |
| `Project command failed` | DB か Redis の障害。または文言の無い失敗 | 時間を置く。書き込みは結果を読み直してから決める |

受け入れケース: `request_id` が `{"n":1}` の要求 → 応答の `request_id` も `{"n":1}` ／ `{not json` → `invalid_message`。次の要求は通る ／ `action` の無い `module_request` → 何も返らない

### 上限

| 対象 | 上限 | 超えたとき |
|---|---|---|
| 一通の大きさ | 16 MiB | close 1009 `Message too large` |
| 一つの接続で処理を待つ要求 | 64 件 | close 1008 `Too many pending messages` |
| 送りきれずに溜まる応答 | 32 MiB | 番号の付いた close を送らずに切る |
| 相手から何も届かない時間 | 120 秒 | 番号の付いた close を送らずに切る |
| DB の一文 | 30 秒 (接続の空き待ち 10 秒) | `Project command failed` |
| Redis の一往復 | 5 秒 | `Project command failed` |

### 切れる条件と張り直し

| close | 理由の文字列 | 条件 | 相手がすること |
|---|---|---|---|
| 4001 | `project token expired` | 接続に使った token の期限 (発行から 3600 秒) | token を取り直して開き直す |
| 4001 | `project credential rotated` | 資格の世代が上がった | 新しい資格で token を取り直す |
| 4001 | `project session expired or revoked` | 要求のときに、期限切れか世代の違いが分かった。その要求には答えない | token を取り直す |
| 1008、1009 | [上限](#上限) | 送りすぎ | 並べる数か大きさを減らす |
| 番号なし | - | 120 秒の無通信、溜まりすぎ、サーバーの停止 | 時間を置いて開き直す |

切れたとき、答えていない要求の結果は不明である。読み取りは送り直してよい。書き込みは読み直して確かめる。

## 利用者のデータ

project が `user_data.columns` で宣言した、利用者ごとの項目を読み書きする。
実装: `native/src/app/project_data.cpp`、`project_dispatch.cpp`

共通の決まり:

- 「有効な項目」は、宣言があり、消した印の無い項目を指す。
- `targetProjectKey` で別の project の項目を扱えるのは `user-data.get` と `user-data.set` だけ。相手の project の
  `data_sharing` に、自分の `project_key` と必要な `access` (`read` か `readwrite`)、`modules`、`columns` の宣言が要る。
- 利用者は module ごとに断れる。断られた module の扱いは操作ごとに書く。

| 名前 | 口 | 認証と認可 | 副作用 | 使う相手 |
|---|---|---|---|---|
| [`user-data.get`](#user-dataget) | `managed_project.get_user_data` | 自分の project。別の project は `data_sharing` の `read` か `readwrite` | なし | `actio`、`aedilis`、`ostiarius`、`schedula`、`volputas` |
| [`user-data.set`](#user-dataset) | `managed_project.set_user_data` | 自分の project。別の project は `data_sharing` の `readwrite` | あり。行を書き、Redis の `project_data:<userId>:<key>` を消す | `actio`、`aedilis`、`schedula`、`volputas` |
| [`user-data.delete`](#user-datadelete) | `managed_project.delete_user_data` | 自分の project だけ。`targetProjectKey` を送っても見ない | あり。項目を `null` にし、Redis の写しを消す | `actio`、`schedula` |
| [`user-data.list`](#user-datalist) | `managed_project.list_user_data` | 自分の project だけ。`claims` は `identity_claims` の宣言が要る | なし | `volputas` |
| [`registration.list`](#registrationlist) | `managed_project.list_registrations` | 自分の project だけ | なし | 公開リポに呼ぶコードは見つからない |

### user-data.get

一人分の項目を読む。

| 要求の項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `userId` | UUID | 必須 | |
| `columns` | 文字列の配列 | 任意 | 省くか空なら、読める項目の全部 |
| `targetProjectKey` | 文字列 | 任意 | 省くと自分 |

応答は、項目名から値への object。

- 行が無い利用者の項目と、断られた module の項目は `null` になる。
- 宣言の無い項目と、共有の範囲の外の項目は、欄ごと省く。エラーにはならない。
- `bigint` は文字列、`timestamp` は ISO 8601 (UTC)、`json` はそのままの値で返る。

共有の宣言が無ければ `Project "<自分>" has no data_sharing grant on project "<相手>"`。相手の管理者が宣言する。

受け入れケース: 宣言した項目と、消した項目を頼む → 宣言した項目だけが返る ／ 断られた module の項目 → `null` ／ 共有の宣言の無い `targetProjectKey` → `error`

### user-data.set

一人分の項目を書く。行が無ければ作る。

| 要求の項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `userId` | UUID | 必須 | |
| `data` | object | 必須 | 項目名から値。`null` で空にする |
| `targetProjectKey` | 文字列 | 任意 | 省くと自分 |

応答は `ok:true` と `updated:文字列の配列` (実際に書いた項目)。
**自分の project では、有効でない項目を黙って捨てる。** 送った数と `updated` の数を比べること。

| `message` | 条件 | 復旧 |
|---|---|---|
| `No valid columns to update`、`No columns to update` | 書ける項目が一つも無い | 宣言か項目名を直す |
| `User has opted out of module "<名>" for project "<key>"` | 断られた module の項目を含む。何も書かない | その module の項目を外す |
| `Columns are not writable through data_sharing: <項目>` | 別の project で、範囲の外の項目を含む。何も書かない | 項目を外すか、宣言を広げる |
| `Project "<自分>" has no readwrite data_sharing grant on project "<相手>"` | 書く宣言が無い | 相手の管理者が宣言する |

受け入れケース: 有効な 3 項目と、消した 1 項目 → `updated` は 3 件 ／ 別の project へ、範囲の外の 1 項目を混ぜる → `error`。どの項目も変わらない

### user-data.delete

自分の project の項目を空にする。行は消さない。
要求は `userId:UUID` (必須) と `columns:文字列の配列`。`columns` を省くと何もしない。
応答は `ok:true` と `deleted:文字列の配列` (空にした項目)。有効でない項目は `deleted` に入らない。

受け入れケース: `columns:["score"]` → `deleted` は `["score"]`。読むと `null` ／ `columns` なし → `deleted` は空。何も変わらない

### user-data.list

条件に合う利用者を、項目と一緒に並べて読む。

| 要求の項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `columns` | 文字列の配列 | 任意 | 有効な項目。省くか空なら全部 |
| `where` | object | 任意 | 有効な項目と値の等しさ。値は文字列、数値、真偽、`null`。複数はすべてを満たすもの |
| `activeAt` | object | 任意 | `column` (必須、`timestamp` の項目) と `at` (ISO 8601、省くと今)。値が無いか、`at` より後の行だけ |
| `claims` | 文字列の配列 | 任意 | `discord_id`、`discord_username` |
| `limit` | 整数 | 任意 | 既定 200。1〜1000 に丸める |

応答は配列で、一件は `userId`、`displayName:文字列か null`、頼んだ項目、頼んだ claim。利用者が断った module の項目と、断られた claim は `null` になる。
断った module の項目を `where` か `activeAt` に使うと、その人は入らない。

- 表に無い項目は読まない。名前を確かめて送る。
- 並びの順は決まっていない。続きを読む方法は無く、`limit` を超えた分があることも分からない。

| `message` | 条件 | 復旧 |
|---|---|---|
| `Column "<名>" is not declared by project "<key>"` | 有効でない項目 | 項目名を直す |
| `Identity claim "<名>" is not declared by project "<key>"` | 宣言の無い claim | 宣言を足す |
| `activeAt requires a timestamp column, got "<名>"`、`limit must be an integer` など | 形の誤り | 要求を直す |

受け入れケース: `where:{"score":5}, limit:1` → 1 件以下の配列 ／ `columns:["missing"]` → `error` ／ 全部の項目を消した project → `[]`

### registration.list

自分の project に行がある利用者を、順に最後まで読む。
要求は `after:UUID` だけで、任意。ほかの項目があれば断る。応答は
`registrations` (`userId:UUID` と `createdAt:ISO 8601 か null` の配列、`userId` の順に 100 件まで) と、
`next` (続きがあれば次の `after` に渡す UUID、無ければ `null`)。
`Invalid registration cursor` は、`after` が UUID でないか、ほかの項目があるとき。

受け入れケース: 101 人いて、`{}` → 100 件と `next` ／ 続けて `{after: next}` → 1 件と `next:null`

## 利用者のプロフィール

project をまたぐ共通の表示名などを読み書きする。許す範囲は `profile_access` の宣言で決まり、宣言は管理者だけが変えられる。
決まりは [auth-schema-profile-boundaries.md](auth-schema-profile-boundaries.md#共通プロフィールのサービス認可) にある。
実装: `native/src/app/project_profile.cpp`

| 名前 | 口 | 認証と認可 | 副作用 | 使う相手 |
|---|---|---|---|---|
| [`project-profile.get`](#project-profileget) | `profile.get` | `profile_access` の `users` に利用者が、`read` に項目があること | なし | `actio`、`aedilis`、`ostiarius`、`schedula` |
| [`project-profile.update`](#project-profileupdate) | `profile.update` | `profile_access` の `users` に利用者が、`write` に項目があること | あり。利用者の共通プロフィールが、ほかの project からも変わって見える | `actio`、`schedula` |
| [`identity-claim.get`](#identity-claimget) | `managed_project.get_identity_claims` | 自分の project の `identity_claims` に宣言があること | なし | `aedilis` |
| [`identity-claim.resolve-user`](#identity-claimresolve-user) | `managed_project.resolve_user_by_claim` | `identity-claim.get` と同じ | なし | `actio` |
| [`user-permission.get`](#user-permissionget) | `managed_project.get_user_permissions` | 自分の project だけ | なし | 公開リポに呼ぶコードは見つからない |

### project-profile.get

利用者のプロフィールのうち、許された項目を読む。
要求は `userId:UUID` (必須) と `fields:文字列の配列` (任意、1 件以上)。ほかの項目があれば断る。`fields` に書けるのは
`login`、`displayName`、`email`、`avatarUrl`、`role`、`bio`、`roleTitle`、`expertise`、`hobbies`。

応答は `id:UUID` と、許された項目。

- 本人が公開していない項目と、断った項目は、欄ごと出ない。
- `email` は許されていても常に `null`。アドレスは渡さない。

| `message` | 条件 | 復旧 |
|---|---|---|
| `Invalid profile request` | 知らない項目、空の `fields` | 要求を直す |
| `Service profile_access grant is missing or invalid` | 宣言が無いか壊れている | 管理者が宣言する |
| `User is outside the service profile_access grant` | 対象の外の利用者 | 管理者が範囲を見直す |
| `User not found` | 利用者がいない | `userId` を確かめる |

受け入れケース: `email` を許された project が読む → `email` は `null` ／ 許されていない項目を `fields` で頼む → `error` ／ 本人が非公開にした `bio` → `bio` の欄が無い

### project-profile.update

利用者のプロフィールを書き換える。

| 要求の項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `userId` | UUID | 必須 | |
| `displayName` | 文字列 | 任意 | 前後の空白を除いて 1〜200 字 |
| `avatarUrl` | 文字列か `null` | 任意 | `http` か `https`、2048 字まで |
| `bio` | 文字列 | 任意 | 10000 字まで |
| `roleTitle` | 文字列 | 任意 | 500 字まで |
| `expertise`、`hobbies` | 文字列の配列 | 任意 | 100 件まで、一件 500 字まで |

応答は `id:UUID` と `updated:文字列の配列` だけ。**書いた後のプロフィールは返らない。** 要るなら `project-profile.get` で読み直す。

固有の失敗は `project-profile.get` と同じ。知らない項目が一つでもあれば `Invalid profile request` で、何も書かない。
本人が断った項目を含むときも、何も書かずに `error` を返す。書く項目が無ければ `No profile fields to update`。

受け入れケース: `displayName:" Name "` と `bio` → `updated` は 2 件。`Name` で保存 ／ `role` を含む → `Invalid profile request`

### identity-claim.get

利用者の Discord の ID と名前を読む。
要求は `userId:UUID` (必須) と `claims:文字列の配列` (任意。`discord_id`、`discord_username`。省くと宣言の全部)。
応答は claim の名前から値への object。値が無いか、本人が断った claim は `null`。
宣言の外の claim は黙って省く。宣言が無いか、省いて一つも残らなければ `error`。

受け入れケース: 宣言が `discord_username` だけで、`claims` なし → `discord_username` だけが返る ／ 本人が断った → `null`

### identity-claim.resolve-user

Discord の ID か名前から、利用者を引く。
要求は `claim:文字列` (`discord_id` か `discord_username`) と `value:文字列` で、どちらも必須。
応答は `userId:UUID` と `displayName:文字列か null`。いないか、本人が断っていれば、応答の `payload` が `null` になる。

受け入れケース: 登録のある名前 → `userId` が返る ／ 同じ名前で、本人が断った後 → `null`

### user-permission.get

利用者が、自分の project の権限をそれぞれ許しているかを読む。意味は
[project-user-permissions.md](../feature/project-user-permissions.md) にある。

要求は `userId:UUID` (必須) と `targetProjectKey` (任意)。自分以外の key を渡すと
`Cross-project permission access is not allowed`。

応答は `permissions` (`key:文字列`、`allowed:真偽`、`state` (`granted`、`denied`、`undecided`)、`purpose:文字列` の配列) と
`optedOutModules:文字列の配列`。

受け入れケース: 自分の key を `targetProjectKey` に渡す → 省いたときと同じ ／ 別の key → `error`

## project の定義

実装: `native/src/app/project_schema.cpp`

### project-schema.update

サービスが起動のときに、自分の定義 (名前、項目、同意の文言など) を Cernere へ合わせる。

| 項目 | 内容 |
|---|---|
| 口 | `managed_project.update_schema` |
| 認証と認可 | 自分の project だけ。管理者が持つ項目は変えられない |
| 副作用 | あり。項目の列を足し、定義と履歴を書く (一つの取引)。その後、この project の利用者データの写しを Redis から消す |
| 使う相手 | `actio`、`schedula` |

| 要求の項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `key` | 文字列 | 任意 | 書くなら自分の project |
| `project` | object | 任意 | `name`、`description` |
| `endpoint` | object | 任意 | `url`、`frontend_url`、`same_server`、`bridge_path` |
| `user_data` | object | 任意 | `columns`。項目名から定義への object |
| `consent`、`signup_fields` | object など | 任意 | [service-registration.md](../setup/service-registration.md#6-権限の宣言-consent-と移行モード-consent_mode) |

`user_data.columns` の一項目:

- 名前は、英字か `_` で始まる英数字と `_`、63 字まで。`:` は使えない。SQL の予約語と `user_id`、`created_at`、`updated_at` も使えない。
- `type` は `text`、`integer`、`bigint`、`boolean`、`timestamp`、`json`、`uuid`。後から変えられない。
- `module` は必須。`default_value` は 16384 字まで。

**毎回、定義の全体を送る。** 前にあって今回無い項目は、消した印が付き、読み書きできなくなる (値は残る)。`user_data` を省くと、
全部の項目がそうなる。

応答は `message:"Schema updated"`、`key`、`columnsAdded` (足した項目の配列)、`adminOwnedFieldsPreserved`
(送られたが、管理者のものなので変えなかった項目の配列。無ければ欄が無い)。管理者のものは `data_sharing`、`identity_claims`、`service_scopes`、`profile_access`、`onsite_mfa`、`consent_mode`、
`composite_origins`、`hub_url`、`service_operations`、`session_operations`。

| `message` | 条件 | 復旧 |
|---|---|---|
| `project key mismatch` | `key` が自分と違う | `key` を直す |
| `Invalid definition: <理由>` | 項目名や型の誤り、型の変更 | 定義を直す |
| `Invalid consent declaration: <理由>` | 同意の宣言の誤り | 宣言を直す |

受け入れケース:
- 項目を一つ足した定義 → `columnsAdded` に 1 件
- `example:column` という項目名 → `Invalid definition: …`。何も変わらない
- `data_sharing` を含む定義 → ほかは反映され、`adminOwnedFieldsPreserved` に `data_sharing`

## OAuth トークンの保管

サービスが利用者の外部サービスのトークンを預ける。動機、暗号化、使い方は [oauth-token-storage.md](oauth-token-storage.md) にある。
預けたトークンは、預けた project だけが読める。実装: `native/src/app/project_dispatch.cpp`

| 名前 | 口 | 認証と認可 | 副作用 | 使う相手 |
|---|---|---|---|---|
| [`oauth-token.store`](#oauth-tokenstore) | `managed_project.store_oauth_token` | 自分の project | あり。作るか、書き換える | `actio`、`aedilis`、`schedula` |
| [`oauth-token.get`](#oauth-tokenget) | `managed_project.get_oauth_token` | 自分の project | なし | `actio`、`aedilis`、`schedula` |
| [`oauth-token.list`](#oauth-tokenlist) | `managed_project.list_oauth_tokens` | 自分の project | なし | `actio`、`schedula` |
| [`oauth-token.delete`](#oauth-tokendelete) | `managed_project.delete_oauth_token` | 自分の project | あり。Cernere から消すだけで、外部サービスの側の取り消しはしない | `actio`、`schedula` |

### oauth-token.store

一つの外部サービスのトークンを、暗号化して保存する。

| 要求の項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `userId`、`provider` | 文字列 | 必須 | 空でない。`userId` は UUID |
| `accessToken`、`refreshToken` | 文字列 | 任意 | |
| `expiresAt` | 文字列 | 任意 | ISO 8601 |
| `tokenType`、`scope` | 文字列 | 任意 | |
| `metadata` | object | 任意 | 省くと `{}` |

省いたか `null` の項目は、前の値を保つ。**`metadata` だけは、省くと空になる。** 応答は `ok:true` と `provider`。
サーバーに暗号化の鍵が無いときは、トークンを平文で保存せずに `CERNERE_SECRET_KEY is not set …` で断る。

受け入れケース: 新しい `accessToken` だけ → `refreshToken` と `expiresAt` は前のまま ／ `metadata` が配列 → `Missing or invalid field: metadata`

### oauth-token.get

一つの外部サービスのトークンを読む。
要求は `userId` と `provider` で、どちらも必須。応答は `provider`、`accessToken`、`refreshToken`、
`tokenType`、`scope` (文字列か `null`)、`expiresAt` (ISO 8601 か `null`)、`metadata:object`、`createdAt`、`updatedAt` (ISO 8601)。
預けていなければ `payload` が `null`。
期限が過ぎていても、そのまま返す。更新はサービスの仕事である。

受け入れケース: 保存した後 → 保存した値がそのまま返る ／ 消した後 → `null`

### oauth-token.list

一人の利用者のトークンを全部読む。
要求は `userId` (必須)。応答は `oauth-token.get` と同じ形の配列で、トークンの値も入る。預けていなければ `[]`。

受け入れケース: 一つ預けた利用者 → 1 件の配列 ／ 預けていない利用者 → `[]`

### oauth-token.delete

一つの外部サービスのトークンを消す。
要求は `userId` と `provider` で、どちらも必須。応答は `ok:true` と `deleted:true`。預けていなくても同じ応答になる。

受け入れケース: 二回続けて消す → どちらも `deleted:true` ／ 消した後の `oauth-token.get` → `null`

## サービス間の直接通信

二つのサービスが、Cernere に引き合わせてもらって直接つなぐ。流れと許可の三段は [peer-relay.md](peer-relay.md) にある。
実装: `native/src/app/managed_relay.cpp`

共通の決まり:

- つなぎ先と引き合わせの値は、サーバーの一つのプロセスのメモリだけにある。**Cernere が再起動すると消える**ので、
  つなぎ直したら `peer.register-endpoint` を送り直す。
- つなぎ先は project ごとに一つで、後から送ったものが前のものを置き換える。接続が切れても、自動では消えない。

| 名前 | 口 | 認証と認可 | 副作用 | 使う相手 |
|---|---|---|---|---|
| [`peer.register-endpoint`](#peerregister-endpoint) | `managed_relay.register_endpoint` | 自分の project | あり。つなぎ先を置き換える | `actio`、`schedula` (`packages/service-adapter` を通す) |
| [`peer.unregister-endpoint`](#peerunregister-endpoint) | `managed_relay.unregister_endpoint` | 自分の project | あり | `actio`、`schedula` (`packages/service-adapter` を通す) |
| [`peer.request`](#peerrequest) | `managed_relay.request_peer` | 相手との組が登録済みで有効。利用者がどちらの project の module も断っていないこと | あり。引き合わせの値を 60 秒覚える | `packages/service-adapter` (今は `userId` を送らないので、必ず失敗する) |
| [`peer.verify-challenge`](#peerverify-challenge) | `managed_relay.verify_challenge` | 自分の project | あり。**成否にかかわらず、一度で使い切る** | `packages/service-adapter` |
| [`project-token.verify`](#project-tokenverify) | `managed_project.verify_token` | どの project でも使える | なし | `packages/service-adapter` |

### peer.register-endpoint

自分につなぐための WebSocket の URL を知らせる。
要求は `saWsUrl` (必須、`ws://` か `wss://` で始まる)。応答は `ok:true`。形が違えば `saWsUrl must be ws://... or wss://...`。

受け入れケース: `http://…` を送る → `error` ／ 二回送る → 後の URL が `peer.request` で返る

### peer.unregister-endpoint

止まる前に、自分のつなぎ先を消す。
要求の項目は無い。応答は `ok:true`。登録していなくても同じ。

受け入れケース: 登録していない → `ok:true` ／ 消した後の相手の `peer.request` → `has not registered an SA endpoint`

### peer.request

相手のつなぎ先と、一度だけ使える引き合わせの値を受け取る。
要求は `target:文字列` (相手の project) と `userId:UUID` で、**どちらも必須**。

応答は `saWsUrl` (相手のつなぎ先)、`challenge` (43 字。相手に渡し、相手が `peer.verify-challenge` で確かめる)、
`expiresAt` (1970 年からのミリ秒)。

| `message` | 条件 | 復旧 |
|---|---|---|
| `relay pair <自分> → <相手> is not registered or inactive` | 組が無い、止まっている、相手が自分 | 管理者が組を登録する |
| `user <userId> has opted out of data sharing …` | 利用者が断っている | つながない |
| `target project <相手> has not registered an SA endpoint` | 相手がまだ登録していない | 時間を置く |

受け入れケース: `userId` なし → `Missing or invalid field: userId` ／ 相手が登録する前 → `error`。登録した後は通る

### peer.verify-challenge

つながれた側が、相手の持ってきた値が自分宛てかを確かめる。
要求は `challenge` と `claimedIssuer` (つないできた相手の project) で、どちらも必須。応答は `valid:true`。
合わなければ `valid:false` ではなく `error` になる。

失敗は `challenge not found` (知らない値、使った後の値、Cernere の再起動の後)、`challenge expired` (60 秒を過ぎた)、
`expected issuer …` と `expected target …` (相手か宛先が違う)。どれも、つなぐ側が `peer.request` からやり直す。

受け入れケース: 同じ値を二回 → 一回目は `valid:true`、二回目は `challenge not found` ／ 別の相手の名を `claimedIssuer` に → `error`。値は使い切り

### project-token.verify

ほかのサービスから受け取った project token が、本物で今も有効かを確かめる。実装: `native/src/app/project_dispatch.cpp`

要求は `token` (必須)。応答は、合えば `valid:true`、`projectKey`、`clientId`、`exp` (秒)。合わなければ `valid:false` だけで、理由は返さない。

受け入れケース: でたらめな文字列 → `valid:false` ／ 資格を作り直す前の token → `valid:false`

## アンケートの回答

`voluptas` の接続だけが使える。決まりは [volputas-survey-responses.md](../feature/volputas-survey-responses.md) にある。
実装: `native/src/app/project_survey.cpp`

- 要求の項目は、書いたものとちょうど同じでなければならない。多くても少なくても断る。
- 失敗は、理由にかかわらず `Voluptas survey command failed` だけを返す。形の誤りか障害かは、呼ぶ側には分からない。

| 名前 | 口 | 認証と認可 | 副作用 | 使う相手 |
|---|---|---|---|---|
| [`voluptas-survey.list-statuses`](#voluptas-surveylist-statuses) | `voluptas_survey.list_response_statuses` | `voluptas` | なし | `volputas` |
| [`voluptas-survey.get`](#voluptas-surveyget) | `voluptas_survey.get_response` | `voluptas` | なし | `volputas` |
| [`voluptas-survey.save`](#voluptas-surveysave) | `voluptas_survey.save_response` | `voluptas` | あり。前の回答を全部置き換える (一つの取引) | `volputas` |

### voluptas-survey.list-statuses

どのアンケートに答え終わったかを調べる。
要求は `userId:UUID` と `surveyIds:UUID の配列` (500 件まで) で、どちらも必須。応答は `answeredSurveyIds:UUID の配列`。

受け入れケース: 答えたものと答えていないものを渡す → 答えたものだけが返る ／ 別の project の接続 → `Voluptas survey command failed`

### voluptas-survey.get

一人の、一つのアンケートの回答を読む。
要求は `userId` と `surveyId` (UUID、必須)。応答は `surveyId`、`submittedAt:ISO 8601`、`answers`。答えていなければ `payload` が `null`。
`answers` の一件は `questionId` と、`textValue` か `intValue` のどちらか。

受け入れケース: 答えていない → `null` ／ 項目を一つ多く送る → `Voluptas survey command failed`

### voluptas-survey.save

一人の、一つのアンケートの回答を保存する。

| 要求の項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `userId`、`surveyId` | UUID | 必須 | |
| `answers` | 配列 | 必須 | 100 件まで。空でもよい |
| `answers[].questionId` | 文字列 | 必須 | 英小文字で始まる、英小文字・数字・`_`・`-`、100 字まで。重ねない |
| `answers[].textValue` | 文字列 | どちらか一つ | 4000 字まで |
| `answers[].intValue` | 整数 | どちらか一つ | 32 ビット |

応答は `surveyId`、`answers`、`submittedAt`。

受け入れケース: 2 件を保存して読む → 同じ 2 件と、同じ `submittedAt` ／ 同じ `questionId` を二つ → `Voluptas survey command failed`。前の回答は残る ／ `answers:[]` → 成功。読むと空の配列

## 企業認証のセッション

会社の入口 (Cloudflare Access) を通った利用者を、Cernere の利用者に結び付けて、短い間だけ使える `ces_` token を渡す。登録と組み込みは
[cloudflare-enterprise-sso.md](../setup/cloudflare-enterprise-sso.md) にある。
実装: `native/src/app/enterprise_session.cpp`、`signing_keys.cpp`

共通の決まり:

- `session` は `userId`、`projectKey`、`organizationId`、`organizationRole`、`authTime` (秒)、`amr` (文字列の配列)、
  `expiresAt` (秒) を持つ。
- token は `ces_` と 43 字。Cernere は token そのものを保存しない。
- 監査の記録には、project と操作の名前だけを残す。
- DB や Redis の障害は、拒否と分けて `error.code` が `enterprise_unavailable`、`retryable:true` で返る (`Enterprise session is temporarily unavailable`)。このとき、手元のセッションを捨てないこと。

| 名前 | 口 | 認証と認可 | 副作用 | 使う相手 |
|---|---|---|---|---|
| [`enterprise-session.login`](#enterprise-sessionlogin) | `enterprise.login` | 企業認証の接続が登録済みで有効な project。証明の署名、宛先、期限と、利用者の対応付け、組織への所属を確かめる | あり。セッションを Redis に書く。対応付けが無ければ、管理者への提案を残す | `concordia` |
| [`enterprise-session.verify`](#enterprise-sessionverify) | `enterprise.verify` | token を受け取った project だけ | なし | `concordia` |
| [`enterprise-session.refresh`](#enterprise-sessionrefresh) | `enterprise.refresh` | `enterprise-session.verify` と同じ | あり。古い token は使えなくなる | `packages/service-adapter` (これを使うサービスは見つからない) |
| [`enterprise-session.logout`](#enterprise-sessionlogout) | `enterprise.logout` | `enterprise-session.verify` と同じ | あり。token を消す | `concordia` |
| [`enterprise-session.revoke-user`](#enterprise-sessionrevoke-user) | `enterprise.revoke_user` | 自分の project の対応付けだけ | あり。管理者が戻すまで、その人はログインできない | `packages/service-adapter` (これを使うサービスは見つからない) |

### enterprise-session.login

会社の入口が付けた証明 (assertion) を渡して、セッションを始める。
回数の上限は、project ごとに 60 秒に 60 回。
要求は `assertion:文字列` (必須、16 KiB まで)。応答は `enterpriseToken` と `session`。
期限は、証明の期限、認証の時刻に最大の経過時間を足した時刻、今に最大のセッションの長さを足した時刻の、一番早いもの。

`単発` とする理由: ふだんは DB、Redis、暗号の計算だけで答える。外を待つのは、証明を確かめる鍵を取り直すときだけで、
team ごとに 6 時間に一度。鍵を待つ間に渡せる途中の結果は無く、最後の結果は秘密の token なので、結果を保持して送り直す
チェーンの仕組みには載せない。鍵を取り直す要求は、最長で 10 秒余計にかかる。一度も鍵を取れていない間は、10 秒に 1 回だけ取りに行く。その間の要求は、待たずに断る。

| `message` | 条件 | 復旧 |
|---|---|---|
| `Enterprise connection is disabled or missing` | 接続が無いか、止まっている | 管理者が登録を確かめる |
| `Cloudflare identity has not been assigned to an active organization member` | 対応付けか所属が無い | 管理者が提案を確定する |
| `Cloudflare assertion, authentication method, or authentication time could not be verified` | 証明が合わない、または古い | 会社の入口からやり直す |
| `Cloudflare authentication predates the current membership or credentials` | 所属か資格が変わる前の認証 | 会社の入口でログインし直す |
| `Enterprise login is not available` | 企業認証の設定が無い | 設定を確かめる |
| `Rate limit exceeded. Please try again later.` | 回数の上限 | 時間を置く |

受け入れケース: 正しい証明 → `ces_` で始まる token と `session` ／ 対応付けの無い利用者 → `error`。管理画面に提案が一件残る ／ 60 秒に 61 回目 → `Rate limit exceeded. Please try again later.`

### enterprise-session.verify

token が今も有効かを確かめ、利用者を知る。
要求は `enterpriseToken` (必須)。応答は `session` の中身がそのまま `payload` になる。

| `message` | 条件 | 復旧 |
|---|---|---|
| `Invalid enterprise session`、`Enterprise session expired or revoked`、`Enterprise session expired or invalid` | token の形が違う、期限切れ、取り消し済み | `enterprise-session.login` からやり直す |
| `Enterprise session expired or authorization changed` | 接続、対応付け、所属、役割、資格のどれかが変わった | 同じ |
| `Enterprise session belongs to another application` | 別の project の token | 自分の token を使う |

受け入れケース: 役割が変わった利用者の token → `Enterprise session expired or authorization changed` ／ 別の project の token → `error`

### enterprise-session.refresh

token を新しいものに入れ替える。
要求は `enterpriseToken` (必須)。応答は `enterprise-session.login` と同じ形。**期限は延びない。** 失敗は `enterprise-session.verify` と同じで、
同時に入れ替えて負けたときは `Enterprise session already used or revoked`。

受け入れケース: 同じ token で 6 本を同時に送る → 一本だけが成功 ／ 入れ替えた後の古い token → `Enterprise session expired or revoked`

### enterprise-session.logout

一つのセッションを終える。
要求は `enterpriseToken` (必須)。応答は `revoked:true`。もう使えない token では、成功ではなく `enterprise-session.verify` と同じ失敗になる。

受け入れケース: 二回続けて送る → 一回目は `revoked:true`、二回目は `error` ／ 別の project の token → `error`

### enterprise-session.revoke-user

一人の利用者の対応付けを止め、その人の全部のセッションを使えなくする。
要求は `userId:UUID` (必須)。応答は `revoked:真偽`。止める対応付けが無ければ `false`。

受け入れケース: 対応付けのある利用者 → `revoked:true`。次の `verify` は `error` ／ 対応付けの無い利用者 → `revoked:false`

## パスキーのログイン

サービスが自分の画面でパスキーを使わせるときに、サーバーが画面と Cernere の間を取り次ぐ。
実装: `native/src/app/passkey.cpp`

| 名前 | 口 | 認証と認可 | 副作用 | 使う相手 |
|---|---|---|---|---|
| [`project-passkey.begin-login`](#project-passkeybegin-login) | `auth.passkey-login-begin` | 自分の project | あり。確認の値を 300 秒覚える | `tirocinium` |
| [`project-passkey.finish-login`](#project-passkeyfinish-login) | `auth.passkey-login-finish` | 自分の project | あり。成否にかかわらず確認の値を使い切る。成功なら、利用者データの行が無ければ作る | `tirocinium` |

### project-passkey.begin-login

パスキーの確認を始め、画面に渡す選択肢を受け取る。
回数の上限は、project ごとに 900 秒に 3000 回。`clientIp` を渡すと、そのアドレスごとに 900 秒に 30 回。

| 要求の項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `client_id`、`target`、`code_challenge` | 文字列 | 必須 | `code_challenge` は S256 の 43 字 |
| `state` | 文字列 | 任意 | |
| `targetMode` | 文字列 | 任意 | `redirect`。ほかの値と省略は `post_message` |
| `code_audience` | 文字列 | 任意 | `service` か `kiosk` |
| `clientIp` | 文字列 | 任意 | 利用者のアドレス。渡さないと、一人の送りすぎを止められない |

応答は `options` (画面の WebAuthn に渡す object) と `challengeOwner` (`anon:` と UUID)。`challengeOwner` は、終わりに同じ値を送る。

受け入れケース: 正しい `code_challenge` → `options` と `challengeOwner` ／ 15 分以内に同じ `clientIp` で 31 回 → `Rate limit exceeded. Please try again later.`

### project-passkey.finish-login

画面の返した署名を確かめ、引き換え用の code を受け取る。
回数の上限は、`project-passkey.begin-login` と同じ数え方。
要求は `project-passkey.begin-login` と同じ項目に、`challengeOwner` と `response` (画面の返した object) を足す。どちらも必須。

| 応答 | 形 |
|---|---|
| ログインできた | `authCode:文字列`。60 秒、一回だけ。引き換えは [service-auth.md](service-auth.md) |
| 同意が要る | `error:"consent_required"`、`code`、`consentRequired:true`、`consentUrl`。**`type` は `module_response` で届く**ので、`payload` を見て分ける。画面を `consentUrl` へ送る (600 秒) |

外へ出す失敗の文言は次だけで、障害を含むほかの失敗はすべて `Passkey authentication failed` になる。

| `message` | 条件 | 復旧 |
|---|---|---|
| `Challenge expired or missing — please retry` | 300 秒を過ぎた、使った後 | 始めからやり直す |
| `Unauthorized: passkey not registered`、`Unauthorized: passkey signature failed` | 知らないパスキー、合わない署名 | 別のパスキーを使う |
| `This account is waiting for approval. Request access from Cernere.` | 利用許可を待っている | Cernere の画面で申請する |
| `This account is locked.` | 止められている | 管理者に確かめる |
| `response is required`、`challengeOwner is required` | 項目が無い | 要求を直す |
| `Rate limit exceeded. Please try again later.` | 回数の上限 | 時間を置く |

受け入れケース: 同じ `challengeOwner` で二回終える → 二回目は `Challenge expired or missing — please retry` ／ `response` が無い → `response is required`

### project-auth.retired

廃止した操作。知らない操作とは別の文言で断り、何もしない。

| 口 | `message` | 移る先 |
|---|---|---|
| `auth.passkey-signup-begin`、`auth.passkey-signup-finish` | `Create the account in the Cernere sign-in window` | Cernere の画面で登録する |
| `auth.login`、`auth.register` | `This sign-in method has been retired. Sign in with a passkey. (password)` | パスキー |
| `auth.mfa-verify` | 同じ文言で、末尾が `(mfa)` | パスキー |
| `auth.edge_assertion` | 同じ文言で、末尾が `(cloudflare_access)` | [企業認証](#企業認証のセッション) |

認証と認可は自分の project、副作用はなし。使う相手は `schedula` (`auth.login`、`auth.register`、`auth.mfa-verify` をまだ呼ぶ)。

受け入れケース: `auth.login` → `This sign-in method has been retired. …` ／ `auth.mfa-send-code` → `Unknown command: …`

## 呼ぶ側の作り

公開リポのコードで確かめた、今の相手の作り。数字は呼ぶ側の値で、Cernere が決めたものではない。

| 相手 | token の渡し方 | 待ちの上限 | `pong` | 切れた後 |
|---|---|---|---|---|
| `actio` | `?token=` | 10 秒 | 返さない | 5 秒後、または次の要求で開き直す |
| `aedilis`、`ostiarius` | `bearer` | 10 秒 | 返す | 5 秒後に開き直す |
| `concordia` | `?token=` | 10 秒 | 返す | 次の要求で開き直す |
| `schedula` | `?token=` | 10 秒 | 返さない | 5 秒後に開き直す |
| `tirocinium` | `?token=` | 10 秒 | 返さない | 次の要求で開き直す |
| `volputas` | `bearer` | 10 秒。過ぎたら接続ごと捨てる | 返す | 次の要求で開き直す |
| `packages/service-adapter` | `?token=` | 10 秒 | 返す | 開き直さない |

新しく作る相手は、`bearer` で渡し、`pong` を返し、同時に待つ要求を 64 件より少なくし、4001 で token を捨てて取り直す。
