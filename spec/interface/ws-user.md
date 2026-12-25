---
title: 利用者の WebSocket /auth
type: interface
service: cernere
domain: session-lifecycle
status: implemented
---

# 利用者の WebSocket `/auth`

Cernere の画面が、ログインした本人の操作を送るための常時接続。この文書は、接続そのものと、全部の操作に共通の決まり、
自分の別の画面へ知らせを送る `relay` を定める。操作ごとの定義は次に分けた。

- 本人の操作: [ws-user-account.md](ws-user-account.md)
- 組織と管理の操作: [ws-user-admin.md](ws-user-admin.md)

メッセージの型の全体と、ほかの二つの WebSocket は [ws-protocol.md](ws-protocol.md) に、action proof の作り方は
[auth-flows.md](auth-flows.md#共通-action-authentication-破壊的操作の-step-up) にある。

実装: `native/src/app/http_upgrade.cpp`、`ws_user_session.cpp`、`ws_channel.cpp`、`ws_inbox.cpp`、`session_store.cpp`、
`session_registry.cpp`、`dispatch.cpp`、`action_policy.cpp`、`native/src/core/ws_protocol.cpp`

## 接続

### session.connect

画面が、ログインの資格を渡して接続を開く。

| 項目 | 内容 |
|---|---|
| 口 | WebSocket `GET /auth` |
| 認証と認可 | 利用者の JWT か、開いているセッションの番号。どちらも合わなければゲストとして開く (401 にはしない) |
| 副作用 | Redis にセッションと利用者の状態 (`logged_in`) を書き、同じプロセスの登録簿に載せる |
| 使う相手 | `browser` |
| 回数の上限 | ゲストは接続元ごとに 20、全体で 2000 本。全部の接続は 10000 本まで |

要求 (資格は次の順に読む):

| 渡し方 | 値 | 注意 |
|---|---|---|
| `Sec-WebSocket-Protocol: session, <番号>`、無ければ `?session_id=` | 前の `connected` で受けた `session_id` | 生きていれば、それを先に使う |
| `Sec-WebSocket-Protocol: bearer, <JWT>`、無ければ `?token=` | 利用者の access token。16 KiB まで | 新しいセッションを作る。16 KiB を超えたら読まない |

- 画面は `bearer` を使う。応答の `Sec-WebSocket-Protocol` には名前 (`bearer` か `session`) だけを返し、値は返さない。
- セッションの期限は、作ってから 7 日と、JWT の期限の、早い方。利用者の access token は 15 分なので、ふつうは 15 分になる。
  期限は延びない。続けて使うには、新しい token でつなぎ直す。

成功の応答は、資格が合えば `connected`、合わなければ `guest_connected`。

| 型 | 項目 |
|---|---|
| `connected` | `session_id:文字列`、`user_state:{ userId, sessionId, state, modules, lastPingAt (秒) }` |
| `guest_connected` | `session_id:文字列` (`guest_` で始まる)。`user_state` は無い |

| 拒否 (接続の前、HTTP) | 条件 | 復旧 |
|---|---|---|
| 429 `Too many guest connections` | ゲストの本数の上限 | 時間を置く |
| 503 `Service unavailable` | DB か Redis に届かない、または止める途中 | 資格を捨てずに、時間を置いてつなぎ直す |
| 404 `{"error":"Not found"}` | `/auth` と `/ws/project` のほかのパスへの upgrade | パスを直す |

| 入力・状況 | 期待結果 |
|---|---|
| `bearer, <正しい JWT>` | `connected`。応答の subprotocol は `bearer` だけ |
| `session, <生きている番号>` | 同じ `session_id` で `connected` |
| 「全部の端末からログアウト」より前の JWT | `guest_connected` |

### session.ping

サーバが 30 秒ごとに `{ type:"ping", ts }` を送り、画面は `{ type:"pong", ts }` を返す。`ts` は秒の数値で、必須。

- `pong` は、利用者の状態の `lastPingAt` を書き換える。応答は無い。
- サーバは ping のたびにセッションを確かめ直す。失効していれば `1008` で切る。確かめられない (DB か Redis の障害) 回は、
  ping を送らずに次の回を待つ。
- 画面から何も届かないまま 120 秒たつと、番号の付いた close を送らずに切る。ping も[待ち行列](#順番と上限)に並ぶので、
  長い操作の間は送られない。

| 入力・状況 | 期待結果 |
|---|---|
| `ts` の無い `pong` | `error` `invalid_message` |
| 別の端末で全部のセッションを失効させた | 次の ping の時点で `1008` `Session revoked` |

### session.guest

ゲストの接続でできる操作は無い。ログインはパスキーの HTTP だけで行い、ゲストの接続が後から認証済みに変わることも無い。
口は `/auth` の全部のメッセージ、副作用は無く、使う相手は `browser` (資格の切れた画面)。

| 送ったもの | `code` | `message` |
|---|---|---|
| `relay` | `guest_restricted` | `Guest sessions cannot use relay` |
| `auth` のほかの module | `guest_restricted` | `Guest sessions can only use 'auth' module. Got '<module>'` |
| `auth.login`、`auth.register`、`auth.mfa-verify` | `auth_error` | `This sign-in method has been retired. Sign in with a passkey. (password)` か `(mfa)` |
| `auth` のほかの操作 | `auth_error` | `payload` が無ければ `Payload required`、あれば `Guest auth action '<操作>' not supported. …` |

1 メッセージは 16 KiB まで (超えたら `1009`)。開いてから 5 分で `1008` `Guest session expired` として切る。

### 順番と上限

- **1 本の接続では、届いた順に 1 つずつ処理する。並列には進めない。** ある操作が終わるまで、同じ接続の次の操作、
  `relay`、ping、ほかの画面から届いた知らせは待つ。別の接続の操作は待たない。
- 処理を待てるメッセージは 64 個まで (`ws_max_pending`)。動いている 1 つは数えない。超えたら
  `1008` `Too many pending messages` で切り、並んでいた残りも処理しない。
- 処理するスレッドは、HTTP と `/ws/project` を含むプロセス全体で 8 本。外のサービスを待つ操作は、終わるまで 1 本を使い続ける。
  長く待つ操作は、[在籍の照合](ws-user-admin.md#glab-membershipreconcile)のように、それぞれの節に上限を書いた。
- 操作は、利用者ごとに 60 秒に 600 回まで。開いている接続を全部合わせて数える。超えた要求は `Rate limit exceeded. Please try again later.` で断り、操作の記録には残さない。
- 操作の途中で切れても、動いている操作は最後まで進む。結果は届かない。まだ始めていない要求は処理しない。
- 画面から届く 1 メッセージは 1 MiB まで (超えたら `1009`)。JSON の深さは 64 まで。
- 画面へ書き込みを待つ量は 32 MiB まで。超えたら、読んでいない相手とみなして切る。

### 切断の番号

| 番号 | `reason` | 条件 | 復旧 |
|---|---|---|---|
| 1008 | `Session revoked` | セッションの期限切れ、失効、停止。ping、要求、届ける知らせのどれかの時点で見つける | access token を取り直してつなぎ直す |
| 1008 | `Account access changed` | 管理者が利用許可を変えた ([user-access.decide](ws-user-account.md#user-accessdecide)) | 許可の状態を確かめてログインし直す |
| 1008 | `Account recovered` | 回復で、すべてのログインを無効にした | ログインし直す |
| 1008 | `Too many pending messages` | 処理待ちが 64 個を超えた | つなぎ直し、応答を待ちながら送る |
| 1008 | `Guest session expired` | ゲストのまま 5 分 | 資格を付けてつなぎ直す |
| 1009 | `Message too large` | 1 メッセージの上限を超えた | 小さくする |
| 無し | - | 120 秒の無通信、書き込み待ちの超過、サーバの停止 | つなぎ直す |

`4001` などの 4000 番台は、`/auth` では使わない。最後の接続が切れると、利用者の状態を `session_expired` にする。
同じ利用者の別の接続が残っていれば変えない。

## 操作の要求と応答

操作は `module_request` で送る。

| 項目 | 型 | 必須 | 値域 |
|---|---|---|---|
| `type` | 文字列 | 必須 | `module_request` |
| `module`、`action` | 文字列 | 必須 | 各節の「口」の `module.action` |
| `payload` | 任意の JSON | 任意 | 操作ごとの要求。無ければ `null` として扱う |
| `action_proof` | 文字列 | [表](#action-proof-の要る操作)の操作で必須 | 32〜512 文字 |

| 応答 | 項目 |
|---|---|
| 成功 `module_response` | `module`、`action`、`payload` (各節の「応答」) |
| 失敗 `error` | `code`、`message` |

- 要求の番号は受け取らず、応答にも付けない。`error` には `module` も `action` も入らない。応答は要求の順に返るので、
  画面は順番で対応させる。
- 業務の拒否は、どれも `code` が `command_error` になる。種類は `message` でしか見分けられない。ほかの文書にある
  番号 (409 など) と符号 (`access_revision_conflict` など) は、`/auth` の応答には出ない。
- `type` が知らない値か、JSON の object でなければ、応答せずに捨てる。
- 要求のたびにセッションを確かめる。この確認で DB か Redis に届かないと、応答せずに要求を捨てる。
  画面は、待つ時間に上限を付ける。

操作の文書では、拒否を `409「文言」` の形で書く。数字は、HTTP でいえば何に当たるかを示す分類で、応答には出ない。

### 操作に共通の拒否

| 分類 | `code` | `message` | 条件 | 復旧 |
|---|---|---|---|---|
| 400 | `invalid_message` | `Failed to parse message` | JSON でない、深すぎる、`module` か `action` が文字列でない | 要求を直す |
| 400 | `command_error` | `Unknown module: <module>`、または module ごとの `Unknown … action` | 知らない操作 | 名前を直す |
| 400 | `command_error` | `<項目> is required` | 必須の文字列が無いか空 | 要求を直す |
| 401 | `command_error` | `Session expired. Please re-authenticate.`、`Session revoked. Please re-authenticate.` | 利用者の状態が無い、処理の直前に失効した | つなぎ直す |
| 403 | `command_error` | `Session not active (state=<状態>)` | 状態が `logged_in` でない | つなぎ直す |
| 403 | `command_error` | `This account is waiting for approval. Request access from Cernere.` | [審査待ちの利用者](#審査待ちの利用者に許す操作)に許さない操作 | 許可を待つ |
| 403 | `command_error` | `Action authentication required` | proof が無い、長さが合わない | パスキーで確認して送り直す |
| 403 | `command_error` | `Action proof is missing, expired, or already used` | 5 分を過ぎた、使った | 同じ |
| 403 | `command_error` | `Action proof does not match this operation` | 人、接続、操作、対象のどれかが違う | 同じ接続で、対象を合わせて取り直す |
| 403 | `command_error` | `System admin required` | システム管理者の操作 | 管理者に頼む |
| 500 | `command_error` | 文は決めていない | 各節に書いていない DB の失敗 | 時間を置く。続くなら管理者へ |

### 審査待ちの利用者に許す操作

利用の許可を待っている (`pending`) 人は、次の本人の操作だけを使える。連携しているアカウントでは、主のアカウントの状態で決める。

- `profile` の `get`、`update`、`update_privacy`、`set_display_name`
- `device_session` の `list`、`revoke`、`revoke_all`
- `login_alert` の `list`、`start`、`verify`、`remove`
- `security_event.list`、`user_access` の `status`、`apply`、`withdraw`
- `signup_fields` の `for_return`、`save`、`user.test_account_deletion`
- `user.get` と `user.delete_account` は、対象が自分のときだけ

[`relay`](#relay) は、この判定を通さない。停止中 (`locked`) の人は、接続も操作もできない。

### action proof の要る操作

次の操作は、直前にパスキーで確認して得た proof が要る。proof は、その人、その接続 (`session_id`)、操作、対象に結び付き、
5 分以内に 1 回だけ使える。

| proof の操作名 | 対象 (`resource`) |
|---|---|
| `login_alert.manage` (`login_alert` の `start` と `remove`) | `channel` |
| `user_access.decide`、`account_recovery.issue`、`account_recovery.freeze` | `userId` |
| `account_recovery.revoke` | `grantId` |
| `device_session.revoke` | `deviceId` |
| `device_session.revoke_all` | 自分の利用者 ID |
| `user.delete_account` | `userId`。省いたら自分の利用者 ID |
| `enterprise.save_connection` | `projectKey` |
| `enterprise.save_identity` (`accept_suggestion` も)、`enterprise.revoke_user` | `projectKey:userId` |
| `organization.delete` | `organizationId` |
| `member.remove`、`member.update_role` | `organizationId:userId` |
| `project_definition.delete` | `id` |
| `org_project.disable` | `organizationId:projectDefinitionId` |
| `managed_project.delete`、`managed_project.update_schema`、`managed_project.rotate_secret` | `key` |
| `oidc_client.rotate_secret`、`oidc_client.update_redirect_uris`、`oidc_client.disable`、`oidc_client.update_consent` | `clientId` |
| `mcp_connector.create` | `project_key` |
| `mcp_connector.update_permissions`、`mcp_connector.set_active` | `connector_id` |
| `mcp_grant.revoke` | `grant_id` |
| `mcp_device.register` | `public_key` |
| `mcp_device.revoke` | `device_id` |
| `consent.decide`、`consent.revoke` | `subjectKind:subjectKey` |
| `discord_bot.update` | `settings` (固定) |

- 対象は前後の空白を除いて 1〜512 文字。合わなければ `Invalid action resource`。
- **確かめる順は、セッション、審査待ち、proof、権限、要求の中身。** 権限や中身で断られても proof は使い終わる。
  やり直すには取り直す。知らない操作では消費しない。

### 監査の記録

- 操作は、成功も失敗も `operation_logs` に 1 行残る。残すのは、利用者、接続、`Module.Action`、要求、結果、
  エラーの文言。`pong`、`relay`、ゲストのメッセージ、共通の拒否のうち `invalid_message` は残さない。
- 要求は、名前に `token`、`secret`、`password`、`passwd`、`credential`、`authorization`、`apikey`、`api_key`、`totp`、
  `privatekey`、`private_key`、`email`、`assertion`、`cloudflaresubject` を含む項目を伏せる。`login_alert` の `code`、
  `consent` と `signup_fields` の `fields`、`signup_fields` の `returnTo` も伏せる。`workload_authority` と
  `mcp_device` は全部を伏せる。
- 記録に失敗しても操作は止めず、サーバのログに出す。

## relay

自分の別の画面へ、任意の JSON を届ける。Cernere は中身を見ず、保存もしない。
要求は `{ type:"relay", target, payload }`、届く側は `{ type:"relayed", from_session, payload }` を受け取る。

| 名前 | `target` | 届く先 | 使う相手 |
|---|---|---|---|
| `relay.broadcast` | `"broadcast"` | 自分のほかの接続の全部 | なし (Cernere の画面は使っていない) |
| `relay.user` | `{ "user": "<利用者 ID>" }` | `broadcast` と同じ | なし |
| `relay.session` | `{ "session": "<セッションの番号>" }` | その接続だけ | なし |

共通の決まり:

- 「自分」には、連携している全部のアカウントを含む。どの宛先でも、他人の接続には届かない。
- 成功しても応答は無い。届く先が 1 本も無くても、`broadcast` と `user` は失敗にしない。
- 届ける直前に、受け手のセッションを確かめ直す。失効していれば届けずに `1008` で切る。
- 同じプロセスの接続にだけ届く。副作用は無く、監査にも残らない。
- 拒否は `code` が `relay_forbidden`、`message` が `Relay is limited to your own sessions`。宛先を直す。
  連携の情報を読めなかったときも同じ応答になる。

### relay.broadcast

送った接続を除く、自分の全部の接続へ届ける。`target` は文字列の `"broadcast"`。

| 入力・状況 | 期待結果 |
|---|---|
| 同じ人の 2 本の接続の片方から送る | もう片方に `relayed`。送った側には何も返らない |
| 連携した別のアカウントも接続している | そちらにも `relayed` |

### relay.user

自分の利用者 ID、連携の番号、連携しているアカウントの ID のどれかを宛先にする。指したアカウントだけでなく、連携の全員へ届く。

| 入力・状況 | 期待結果 |
|---|---|
| 他人の利用者 ID | `relay_forbidden` |
| 自分の利用者 ID | `relay.broadcast` と同じ |

### relay.session

一つの接続を指す。自分の番号を指せば、自分に返る。

| 入力・状況 | 期待結果 |
|---|---|
| 他人の接続の番号、または無い番号 | `relay_forbidden` |
| 自分の別の接続の番号 | その接続にだけ `relayed` |

## サーバから届く知らせ

要求への応答のほかに、次が届く。

| 型 | 中身 | 条件 |
|---|---|---|
| `event` (`event` は `security_alert`) | `payload:{ id, kind, severity, detail, createdAt, securityUrl }` | 自分に[セキュリティの出来事](ws-user-account.md#security-eventlist)が起きた。5 秒おきの配送で、接続している画面にだけ届く |
| `relayed` | [relay](#relay) | 自分の別の接続が送った |
| `ping` | `ts` | [session.ping](#sessionping) |

届かなかった知らせを後から送り直すことはしない。画面を開いたら `security_event.list` で読む。
