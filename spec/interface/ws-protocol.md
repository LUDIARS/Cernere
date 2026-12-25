# WebSocket プロトコル

Cernere は **3 経路** の WebSocket を公開する。すべて uWebSockets.js ベースで、メッセージは JSON テキスト。

| パス | 認証 | 用途 |
|---|---|---|
| `/auth?token=<jwt>` または `?session_id=<id>` | user JWT or session | エンドユーザの常時接続 (操作の認可ゲート) |
| `/ws/project?token=<projectJwt>` | project token (HS256) | 外部サービスのサーバ ↔ Cernere |
| `/auth/composite-ws?ticket=<ticket>` | auth_session ticket | composite ログイン中のデバイス検証ハンドオフ |

## 共通メッセージ型

### Server → Client

```json
{ "type": "connected", "session_id": "...", "user_state": {...} }
{ "type": "ping",      "ts": 1234567890 }
{ "type": "module_response", "request_id": "uuid", "module": "...", "action": "...", "payload": {...} }
{ "type": "error",     "code": "command_error", "message": "...", "request_id": "uuid" }
{ "type": "relayed",   "from_session": "...", "payload": {...} }
```

### Client → Server

```json
{ "type": "pong", "ts": 1234567890 }
{ "type": "module_request", "request_id": "uuid", "module": "...", "action": "...", "payload": {...} }
{ "type": "relay",  "target": "broadcast" | { "user": "..." } | { "session": "..." }, "payload": {...} }
```

## 経路 1: `/auth` (ユーザ WS)

```mermaid
sequenceDiagram
    autonumber
    participant U as ブラウザ
    participant CS as Cernere /auth
    participant SR as SessionRegistry
    participant R as Redis (ustate)

    U->>CS: GET /auth?token=<jwt>
    CS->>CS: resolveWsAuth() — JWT verify or session_id lookup
    alt 認証 OK
        CS->>SR: register(userId, sessionId)
        CS->>R: SET ustate:<userId> = LoggedIn
        CS-->>U: { type:"connected", session_id, user_state }
    else 認証 NG
        CS-->>U: アップグレード後ゲストとして開く<br/>(promoted=false, isGuest=true)
        Note over CS: ゲストは module_request 不可、login のみ
    end

    loop 30 秒間隔
        CS-->>U: { type:"ping", ts }
        U-->>CS: { type:"pong", ts }
        CS->>R: updateLastPing
    end

    U->>CS: { type:"module_request", module, action, payload }
    CS->>CS: dispatch (commands.ts)
    CS-->>U: { type:"module_response", payload }

    U->>CS: { type:"relay", target:"broadcast", payload }
    CS->>SR: 同一 user の他 session に broadcast
```

- ゲスト接続 (token なし) も許容するが、操作可能なコマンドは login 系のみ
- `promoted=true` になるとゲスト → 認証済みに昇格
- close 時に `ustate` を `SessionExpired` に遷移、SessionRegistry から削除

## 経路 2: `/ws/project` (プロジェクト WS)

```mermaid
sequenceDiagram
    autonumber
    participant S as サービス (Schedula 等)
    participant CS as Cernere /ws/project
    participant PR as project-registry (in-memory)
    participant DB as PostgreSQL

    S->>CS: GET /ws/project?token=<projectJwt>
    CS->>CS: verifyProjectToken (HS256)
    CS->>DB: managed_projects.isActive チェック
    CS->>PR: addConnection(projectKey, connectionId, clientId)
    CS-->>S: { type:"connected", connection_id, project_key, client_id }

    loop 30 秒間隔
        CS-->>S: { type:"ping", ts }
        S-->>CS: { type:"pong", ts }
    end

    S->>CS: { type:"module_request", module:"managed_project",<br/>  action:"get_user_data",<br/>  payload:{ userId, columns } }
    CS->>CS: dispatchProjectCommand(projectKey, ...)
    CS->>DB: SELECT FROM project_data_<projectKey>
    CS-->>S: { type:"module_response", payload:{...} }

    S--xCS: 切断
    CS->>PR: removeConnection(projectKey, connectionId)
```

- WS セッションに `projectKey` が bind される。コマンドの payload で他プロジェクトを指定して書き換える攻撃をブロック
- 接続レジストリは in-memory (プロセスローカル)。ダッシュボードの `connectionCount` / `lastConnectedAt` の供給源
- 詳細: [project-connection-registry.md](project-connection-registry.md)

### dispatch 対応コマンド (主要)

| `module.action` | 説明 |
|---|---|
| `profile.get` / `profile.update` | 管理者所有の `profile_access` で対象 user・項目・操作を制限 ([契約](auth-schema-profile-boundaries.md)) |
| `auth.login` / `auth.register` / `auth.mfa-verify` | composite 認証の relay (ブラウザ → サービス → Cernere) |
| `managed_project.get_user_data` / `set_user_data` / `delete_user_data` | 動的テーブルの user データ操作 |
| `managed_project.update_schema` | プロジェクト自身のスキーマ更新 |
| `managed_project.rotate_secret` | system admin限定。project secretを再発行し、平文を一度だけ返す |
| `managed_project.store_oauth_token` 他 | OAuth トークンを Cernere に預ける ([oauth-token-storage.md](oauth-token-storage.md)) |
| `managed_project.verify_token` | peer から渡された project token のリモート検証 ([peer-relay.md](peer-relay.md)) |
| `volputas_survey.list_response_statuses` / `get_response` / `save_response` | Volputas設問に対する本人回答の参照・transactional replace |
| `managed_relay.register_endpoint` 他 | サービス間直接通信の調停 ([peer-relay.md](peer-relay.md)) |

### Volputas survey response command

3 commandは、認証済みproject WSの`projectKey`が`volputas`の場合だけ利用できる。
他projectはpayload検証やDBアクセスより先に拒否する。

```json
{
  "module": "volputas_survey",
  "action": "save_response",
  "payload": {
    "userId": "Cernere user UUID",
    "surveyId": "Volputas survey UUID",
    "answers": [
      { "questionId": "rating", "intValue": 4 },
      { "questionId": "comment", "textValue": "..." }
    ]
  }
}
```

- `list_response_statuses`: `{ userId, surveyIds }` →
  `{ answeredSurveyIds: string[] }`
- `get_response`: `{ userId, surveyId }` →
  `{ surveyId, answers, submittedAt } | null`
- `save_response`: `{ userId, surveyId, answers }` →
  `{ surveyId, answers, submittedAt }`

`submittedAt`はUTC ISO 8601文字列としてWSへ返す。1回答はTEXT / INTEGERのexactly
one、question IDは`^[a-z][a-z0-9_-]{0,99}$`、回答は最大100件、TEXTは最大4,000文字で
PostgreSQLが保存できないU+0000と、UTF-8変換で値が変わるunpaired surrogateを許可しない。

Cernereが認証するのはproject WSのVolputas service identityである。payload
`userId`と元のuser project-token subjectの一致は、tokenを検証するVolputas ingressが
保証する。詳細は
[Volputasアンケート回答保管](../feature/volputas-survey-responses.md)。

## 経路 3: `/auth/composite-ws` (composite 認証 WS)

```mermaid
sequenceDiagram
    autonumber
    participant U as ブラウザ
    participant CW as Cernere composite-ws
    participant R as Redis (auth_session)
    participant DB as PostgreSQL

    U->>CW: GET /auth/composite-ws?ticket=<ticket>
    CW->>R: GET auth_session:<ticket>
    alt session 存在 + state != "expired"
        CW-->>U: { type:"state", state:"pending_device" }
    else
        CW-->>U: { type:"error", retryable:false, reason:"session expired" }
        CW->>U: ws.end(4401)
    end

    loop 30 秒間隔
        CW-->>U: { type:"ping", ts }
        U-->>CW: { type:"pong", ts }
    end

    U->>CW: { type:"device", payload:{ machine, browser } }
    CW->>CW: identity-verification.checkDevice
    alt trusted
        CW->>DB: users.lastLoginAt 更新
        CW->>CW: ensureUserProjectRow (session.projectKey が存在すれば)
        CW->>R: auth_session.state = "authenticated"
        CW-->>U: { type:"state", state:"authenticated" }
        CW-->>U: { type:"authenticated", authCode }
        CW->>U: ws.end(1000)
    else 未知 → challenge
        CW-->>U: { type:"state", state:"challenge_pending",<br/>  data:{ deviceToken, anomalies, emailMasked } }
        U->>CW: { type:"verify_code", code:"123456" }
        CW->>CW: verifyChallenge → 成功なら trusted_devices INSERT
        CW->>CW: ensureUserProjectRow
        CW-->>U: { type:"authenticated", authCode }
    end
```

- 1 ticket = 1 WS 接続。再接続は同じ ticket で可能
- `ticket` 自体は 10 分 TTL。完了 / 期限切れで Redis から削除
- 詳細: [identity-verification.md](identity-verification.md)

## クロスプロジェクト user data

`managed_project.get_user_data` / `managed_project.set_user_data` は
`payload.targetProjectKey` を指定するとクロスプロジェクトアクセスになる。
対象 project の `schema_definition.data_sharing` が caller project を許可し、要求列の
`module`と`columns`がgrant範囲内である場合だけ実行する。

- 読み取り: `access: read` または `readwrite`
- 書き込み: `access: readwrite` のみ
- `columns`明示時は管理者が選択したカラムだけを許可する
- `modules`と`columns`を併記した場合は両方に含まれるカラムだけを許可する
- `columns: []`はdeny-all、`columns`省略は既存定義との互換動作
- 書き込み要求に範囲外の列が 1 つでもあれば、部分更新せず要求全体を拒否する
- `targetProjectKey` 省略時または caller と同じ場合は従来どおり自己 project の操作になる
- `data_sharing`を変更できるのはsystem adminのみ。project WSのschema auto-syncに
  同フィールドが含まれても除外し、現行の管理者設定を保持する

EducationLab はこの経路で `vantan_user` の `profile` module（名前・役職・学科）を初回登録する。

EducationLabのproject credential自体は固定配布せず、Excubitorがspawn直前に
`POST /api/auth/project-launch-credential`を呼んで取得する。Cernereは発行履歴を
暗号化してDBへ永続化し、現行credentialだけを有効にする。

## 回数の上限

`/auth` の操作は、利用者ごとに 1 分 600 回まで。開いている接続の全部を合わせて数える。超えた要求は `Rate limit exceeded. Please try again later.` で断る。

## エラー応答

REST はステータスコードを `400 / 401 / 403 / 404 / 429 / 500` で返す ([server/src/app.ts](../../server/src/app.ts) の `classifyError`)。
WS は `{ type:"error", code, message, request_id? }` で返し、致命的エラーは `ws.end(4xxx, reason)` で切断する。

`/ws/project` の失敗には `error: { code, retryable }` も載せる。呼ぶ側は `message` ではなくこれで分ける。外側の `code` は `command_error` のまま。

| `error.code` | `retryable` | 条件 |
|---|---|---|
| `unknown_command` | `false` | 知らない操作 |
| `invalid_request`、`unauthenticated`、`forbidden`、`not_found`、`conflict`、`gone`、`too_large`、`unprocessable`、`not_implemented` | `false` | 要求か資格を直さないと通らない |
| `rate_limited`、`upstream_failed`、`unavailable` | `true` | 時間を置けば通りうる。DB か Redis の障害は `unavailable` |
| `internal` | `false` | 上のどれでもない |

操作が決めた番号 (`enterprise_unavailable` など) があれば、それを `error.code` に入れる。
`retryable` は、副作用が起きていないことを保証しない。書き込みは、読み直してから送り直す。

## ping/pong タイムアウト

| 経路 | 間隔 | timeout 動作 |
|---|---|---|
| `/auth` | 30s | uWS `idleTimeout: 120` → 切断、ustate=SessionExpired |
| `/ws/project` | 30s | uWS `idleTimeout: 120` → close → registry から削除 |
| `/auth/composite-ws` | 30s | uWS `idleTimeout: 60` → close (ticket は TTL まで残る) |
