# 認証フロー一覧

> **2026-10-14: 利用者のログインはパスキーのみになった** ([../plan/2026-10-14-passkey-only-authentication.md](../plan/2026-10-14-passkey-only-authentication.md))。
> 下の「user (email/pw)」「user (OAuth)」「composite の email + pw」は廃止済みで、入口は `410 login_method_retired` を返す。
> OAuth はアカウント連携 (と §7 のログイン通知の宛先確認) だけに使う。`/api/auth/login` の `client_credentials` / `project_credentials` は残る。
> 現行の利用者の経路は「パスキーで続ける」(§パスキー: 入口の統合) を参照。廃止経路の節は経緯として残す。

Cernere がサポートする 6 種類の認証経路。すべて最終的に **HS256 JWT (`JWT_SECRET`)** で署名される。

通常 user / tool / MFA 待ち token の用途は明示的に分離する。旧用途なし token と
旧 Redis session は拒否し、未配線の composite MFA 完了は成功扱いしない。
現行の制約と移行条件は [トークン用途・既定値・プロフィールの境界](auth-schema-profile-boundaries.md) を参照。

> **別経路 — user×project token は PASETO Ed25519**: 「ログイン中ユーザ × 参照先 project」の短命トークン (`POST /api/auth/project-token`) は本表の 5 経路とは別物で、**PASETO Ed25519 (公開鍵署名・`aud` 必須)** で署名する。マスタ `JWT_SECRET` で署名する旧 HS256 フォールバックは、鍵の leaf 横展開と `aud` 無し横断偽造を許すため撤去した。詳細は [../setup/service-registration.md](../setup/service-registration.md) §3。

| 経路 | 入力 | 出力 | 用途 |
|---|---|---|---|
| user (passkey) | WebAuthn assertion (登録とログインを区別しない) | access + refresh / Device Credential | エンドユーザのログイン (唯一の経路) |
| ~~[user (email/pw)](#1-user-email--password)~~ | — | 410 | 廃止 (2026-10-14) |
| ~~[user (OAuth)](#2-user-oauth-github--google)~~ | — | 410 | 廃止。連携専用 |
| [project](#3-project-credentials) | client_id + client_secret | project token | サービスのサーバ認証 |
| project launch | launcher project credential | 起動対象project credential | Excubitorによる起動時rotate |
| [tool](#4-tool-client-credentials) | client_id + client_secret | tool token | CLI / API ツール認証 |
| [composite](#5-composite-埋め込みログイン) | パスキー (新規作成は Cernere の popup のみ) | one-time authCode | サービス内 SPA 埋め込みログイン |
| [edge assertion](#6-edge-assertion-エッジ認証のバイパス) | 上流エッジの署名済みアサーション (Cloudflare Access JWT) | one-time authCode | 企業 SSO 配下の Hub (再ログイン無し) |

---

## 1. user (email + password)

```mermaid
sequenceDiagram
    autonumber
    participant U as ブラウザ
    participant CS as Cernere Server
    participant DB as PostgreSQL
    participant R as Redis

    U->>CS: POST /api/auth/login<br/>{ email, password }
    CS->>R: ratelimit:login:<email> (<= 10/15min)
    CS->>DB: SELECT users WHERE email = ?
    CS->>CS: bcrypt.compare(password, hash)
    alt mfaEnabled
        CS-->>U: { mfaRequired: true, mfaMethods }
        U->>CS: POST /api/auth/mfa-verify<br/>{ token, method, code }
    end
    CS->>DB: refresh_sessions に refreshToken INSERT
    CS-->>U: { user, accessToken (HS256), refreshToken }
```

- Rate limit: `login:<email>` で 15 分 10 回
- Token: `accessToken` HS256 60 分、`refreshToken` UUID 30 日
- `users.lastLoginAt` を now() に更新

## 2. user (OAuth: GitHub / Google)

```mermaid
sequenceDiagram
    autonumber
    participant U as ブラウザ
    participant CS as Cernere Server
    participant P as Provider (GitHub/Google)
    participant DB as PostgreSQL
    participant R as Redis

    U->>CS: GET /auth/github/login<br/>または /auth/google/login
    CS->>U: 302 → Provider authorize<br/>+ Set-Cookie: cernere_csrf_state
    U->>P: ログイン + 同意
    P->>U: 302 → /auth/<provider>/callback?code&state
    U->>CS: GET callback
    CS->>CS: csrf state を Cookie と照合
    CS->>P: token exchange (code → access_token)
    CS->>P: GET /user (profile)
    CS->>DB: users UPSERT (githubId / googleId 一致で update)
    alt composite mode (state="composite:<origin>:<uuid>")
        CS->>R: SET authcode:<code> TTL 60s<br/>{ accessToken, refreshToken, user }
        CS-->>U: 302 → /composite/callback?code&origin
    else 通常モード
        CS->>R: SET session:<id> TTL 7d (OAuth session)
        CS-->>U: 302 → /<br/>+ Set-Cookie: ars_session
    end
```

- CSRF: state パラメータ + Cookie で二重検証
- Composite mode: PC は `redirect_uri` へ authCode を返し、呼び出し元が state を照合する。
  popup を使うクライアントは authCode を親 SPA に postMessage する

## パスキー: 入口の統合 (2026-10-14)

1. 画面は「パスキーで続ける」1 つ。global は `login-begin` → `login-finish`、Composite は `composite-login-begin` → `composite-login-finish`。両者の challenge を相互利用しない。
2. 取消・パスキー無しのときは「アカウントが無い」と言わず、再試行 / 他の端末にある (ブラウザのクロスデバイス QR・`/recover` のリカバリー QR) / 新しく始める の順に出す。
3. 新しく始める: Cernere の origin で `signup-begin` (name・email を受け取らない) → `create()` → `signup-finish` → `/onboarding` (名前・リカバリー QR・PC ならスマホ追加・通知)。埋め込み先から来た場合は戻って silent SSO で authCode を渡す。project WS の `passkey-signup-*` は 410 `signup_moved_to_popup`。
4. 別端末の追加 (`device-link` → `device-register-begin/finish`) は候補を保留し、追加する端末に出た 4 桁を元端末で入力して承認 (`device-pairing-approve`、action proof `passkey.pairing_approve`) したときだけ有効になる。
5. リカバリー QR (`recovery-code-*`, `recovery-confirm-*`) は 24 時間の回復待機の後に確定する。待機中は旧キーで取り消せる。admin は対象外。
6. 最初のユーザーを自動で admin にしない (`cernere-container.sh admin grant-admin <userId>`)。新設時だけは [本人限定の初回設定](../../native/deploy/FIRST_INSTALL.md#最初の管理者を登録する新設専用) を使う。

## 利用許可 (許可制 案 A、2026-10-15)

設計: [../plan/2026-10-14-registration-approval-design-astra.md](../plan/2026-10-14-registration-approval-design-astra.md)。

| 状態 | できること |
|---|---|
| `pending` (新規登録の既定) | Cernere 内の本人用操作だけ (プロフィール・パスキー・リカバリー QR・通知・端末・利用申請・退会)。他は `approval_required` (403) |
| `active` | admin が許可。既存の組織ロール・共有設定・サービス権限の範囲 |
| `locked` | 全セッション・トークン発行を拒否 (`assertUserSessionCurrent`) |

- authCode は用途 (`audience`) を持つ。サービス向け (popup / redirect の `target`、project WS、silent SSO、edge、open URL) は active 必須。
  Cernere 自身の `/login` 用 (`cernere`) は pending でも出すが、`/api/auth/exchange` は Origin が Cernere の画面のときだけ受け付け、kiosk 交換は拒否する。
- user×project token と OIDC の同意・トークン交換・userinfo は active 必須。
- WS `user_access`: 本人の `status` / `apply` / `withdraw`、admin の `list` / `decide` (action proof `user_access.decide`、expected revision)。
- `grant-admin` は admin と active を同時に付ける。migration 071 は 068 適用前からいた pending の利用者を active にする (監査 `pre_approval_backfill`、068 以降の登録者は対象外)。審査待ちの申請は 15 分ごとに件数だけ admin へ通知する。
- ロックアウトの下流サービスへの伝播 (失効イベント・オンライン認可) は未実装 (設計書 §3.5)。

## サービスの権限確認 (同意、2026-10-15)

設計: [../plan/2026-10-15-service-consent-design.md](../plan/2026-10-15-service-consent-design.md)。宣言の書き方は
[../setup/service-registration.md §6](../setup/service-registration.md#6-権限の宣言-consent-と移行モード-consent_mode)。

サービス向けの authCode (`audience = "service"`) は、`requireActiveUser` の直後に同意の関門
(`server/src/consent/gate.ts`) を通る。判定は全経路で `consent/requirement.ts` の 1 か所。

| `consent_mode` | 動作 |
|---|---|
| `off` (既定) | 判定しない。マージ時点で既存サービスのログインは変わらない |
| `warn` | 判定し、未充足でも通す。`consent.would_block` を auth ログに記録 |
| `enforce` | 未充足なら authCode を出さず `consent_required` を返す |

### 経路ごとの応答

| 経路 | 対象の特定 | 同意が要るときの応答 |
|---|---|---|
| ダッシュボード「開く」 WS `managed_project.open_url` | projectKey | `{ consentRequired: true, consentUrl }`。ダッシュボードは開いたタブで `consentUrl` を表示。同意後は `frontend_url?code=` へ遷移 |
| popup / redirect `POST /api/auth/passkey/composite-login-finish` (`target`, `targetMode`) | `target` origin → `endpoint.frontend_url` の origin | `403 { error: "consent_required", code, consentRequired, consentUrl }`。popup はそのまま `/consent` を開き、同意後に opener へ `{ type: "cernere:auth", authCode }` を postMessage (redirect は `?code=`) |
| silent SSO `POST /api/auth/composite-session-code` (`target`, `targetMode`) | `target` origin | 同上 (403 `consent_required`)。画面の無い呼び出し元は popup (対話) に切り替える |
| project WS `auth.passkey-login-finish` | 接続の projectKey | 戻り値が `{ error: "consent_required", consentRequired: true, consentUrl }` (authCode なし)。サービスは `consentUrl` を popup で開き、同意後に frontend_url の origin へ postMessage される authCode を受け取る |
| composite WS (`/auth/composite-ws`) | auth session の projectKey | `{ type: "consent_required", consentUrl }` を送って接続を閉じる |
| edge assertion WS `auth.edge_assertion` (`returnTo` 任意) | 接続の projectKey | 戻り値が `{ error: "consent_required", consentRequired: true, consentUrl }`。Hub は `consentUrl` へ redirect。同意後は `returnTo` (無ければ frontend_url の origin) へ戻るので、Hub はアサーションを再送してログインし直す |
| OIDC `/oidc/authorize` → `/oidc/consent` | client_id | 同意画面を `requirement.ts` の表示データで描く。`POST /api/auth/oidc/approve { request_id, recommended }`。保存済みで足りれば画面を省略して承認。`enforce` で選ばずに承認すると `403 consent_required` |

- 対象を特定できない経路 (送り先の無い REST composite・未登録 origin) は判定しない (ログだけ)。
- `consentUrl` は `<frontendUrl>/consent?ticket=<consentTicket>`。ticket は Redis に 10 分・使い切りで、
  継続先 (postMessage の origin / redirect URL) は発行時に「composite 許可 origin + 対象サービスの frontend_url の origin」で
  検証した値だけを持つ。`/consent` はクエリから戻り先を受け取らない (open redirect 防止)。
- `/consent` の API: `GET /api/consent/ticket?ticket=` (表示データ)、`POST /api/consent/decide { ticket, decision: "grant" | "deny", recommended }`
  (戻り値 `{ kind: "post_message", origin, message } | { kind: "redirect", url } | { kind: "none" }`)。
  ブラウザ経路の ticket は Cernere の画面 (Origin) か本人の Bearer から、サービス経由 (project WS / edge) の ticket は
  本人の Bearer が必須 (`401 consent_session_required`。画面はログインを求める)。サービスの backend に代理で同意させない。
- 拒否 (`decision: "deny"`): 同意を保存せず、継続先へ `consent_denied` を返す (postMessage `{ type: "cernere:auth", error: "consent_denied" }`、
  redirect `?error=consent_denied`)。OIDC の拒否は従来どおり `error=access_denied`。
- 推奨の拒否はデータ提供側で効く: `profile.get` は渡さない / `profile.update` は 403、identity claim は `null` (逆引き不可)、
  `user_data.module:*` は既存の module opt-out (列の NULL 化・読み出しも `null`)、OIDC は id_token / userinfo から claim を外す。
- 利用開始後の見直しは `/data-optout` (「サービスの権限」) と WS `consent.list` / `consent.get` / `consent.decide` / `consent.revoke`
  (decide / revoke は action proof `consent.decide` / `consent.revoke`、resource `<subjectKind>:<subjectKey>`)。
  revoke は利用停止で、identity.basic 以外を全て拒否として反映し、次のログインで再び確認する。

以下の「Passkey アカウント作成」「Passkey 他デバイス登録」は 2026-10-14 以前の記述。現行は上と設計書を正とする。

## Passkey アカウント作成

- `POST /api/auth/passkey/signup-begin` は `name` (必須) と `email` (**任意**) を受け取り、
  discoverable credential (`residentKey=required`) の WebAuthn 作成 options と短命 `signupId` を
  返す。パスワードは受け取らない。email 無しなら `users.email = NULL` のまま登録される
  (Windows Hello 等の passkey だけでアカウントが成立する)。
- `POST /api/auth/passkey/signup-finish` は `signupId` と attestation を検証し、User Verification
  成功後にのみ `users(password_hash=NULL)`・`passkeys`・refresh session を同一 transaction で作る。
- 登録・ログインとも User Verification を必須とする。Windows では Windows Hello の生体認証または
  端末 PIN が使われる。
- 既存ユーザーへの passkey 追加は bearer 認証済みの `register-begin` / `register-finish` を使い、
  既存パスワードとの紐付けは行わない。

## Passkey 他デバイス登録 (one-time device link)

email 無しアカウントは新しい端末でログイン手段を持たないため、ログイン済み端末から
one-time リンクを発行して新端末の passkey を追加する
(spec/plan/passkey-default-authentication.md §7 の本人による追加登録経路。
スマホも同じ経路で、その端末自身の credential を登録する — パスワードへのフォールバックはしない)。

1. ログイン済み端末: `POST /api/auth/passkey/device-link` (bearer + 既存 passkey 保持者は
   `X-Cernere-Action-Proof` 必須) → `{ url, expiresIn }`。token は 32 byte 乱数で、
   Redis には SHA-256 digest のみを TTL 15 分で保存する。
2. 新端末: URL (`/device-register?token=...`) を開き `POST /api/auth/passkey/device-register-begin`
   → grant を GETDEL (単回消費) し、registration options + `ceremonyId` を返す。
3. 新端末: `POST /api/auth/passkey/device-register-finish` — UV 必須で attestation を検証し、
   passkey 追加 + refresh session 発行 (= その端末はそのままログイン状態になる)。
4. begin 時点で token を消費するため、ceremony 中断時はリンクを再発行する (fail-closed)。
5. 発行元の認可状態を grant/ceremony に保存し、begin と finish で再検証する。元セッション失効後の追加登録と旧形式リンクは拒否する。
- アカウントリンク: `state="link:<userId>"` で既存ユーザに OAuth ID を後付け追加

## 3. project (client_credentials)

```mermaid
sequenceDiagram
    autonumber
    participant S as 外部サービス (Schedula 等)
    participant CS as Cernere Server
    participant DB as PostgreSQL

    S->>CS: POST /api/auth/login<br/>{ grant_type:"project_credentials",<br/>  client_id, client_secret }
    CS->>CS: ratelimit:project_login:<client_id> (10/5min)
    CS->>DB: SELECT managed_projects WHERE client_id
    CS->>CS: bcrypt.compare(secret, hash)
    CS-->>S: { tokenType:"project",<br/>  accessToken (HS256),<br/>  expiresIn: 3600,<br/>  project: {...} }

    Note over S,CS: 取得した token で /ws/project に接続
    S->>CS: GET /ws/project?token=<projectToken>
    CS->>CS: verifyProjectToken (HS256)
    CS->>DB: managed_projects.isActive チェック
    CS-->>S: WebSocket Open<br/>{ type:"connected", connection_id, project_key, client_id }
```

- Token は HS256 (`JWT_SECRET` 共有)。RS256/JWKS は廃止
- `/ws/project` 接続成立時、メモリレジストリに登録 → ダッシュボード「使用中」バッジが点灯
- WS では `module_request`/`module_response` 形式で `managed_project.*`, `managed_relay.*`, `auth.*` コマンドを呼ぶ

## 4. tool (client_credentials)

```mermaid
sequenceDiagram
    autonumber
    participant T as CLI / Tool
    participant CS as Cernere Server
    participant DB as PostgreSQL

    T->>CS: POST /api/auth/login<br/>{ grant_type:"client_credentials",<br/>  client_id, client_secret }
    CS->>DB: SELECT tool_clients WHERE client_id
    CS->>CS: bcrypt.compare(secret, hash) + isActive
    CS->>DB: UPDATE tool_clients.lastUsedAt
    CS-->>T: { tokenType:"tool",<br/>  accessToken (HS256, scopes claim),<br/>  expiresIn: 3600,<br/>  client }
```

- `tool_clients.scopes` (JSONB) を JWT claim に含める
- 用途: 自動化スクリプト、E2E テスト、運用ツール

## 5. composite (埋め込みログイン)

外部サービスの SPA に Cernere ログイン UI を埋め込むためのフロー。
プロジェクトサーバ経由 (CORS-free) または 直接 REST の 2 経路。

```mermaid
sequenceDiagram
    autonumber
    participant U as エンドユーザ (サービス SPA)
    participant SF as サービス (front)
    participant SS as サービス (server)
    participant CS as Cernere Server
    participant CW as Cernere composite WS
    participant R as Redis

    rect rgba(220,240,255,0.5)
    Note over U,SS: 経路A: サービスサーバ経由 (project_credentials → auth.login)
    U->>SF: フォーム submit (email, password)
    SF->>SS: POST /api/cernere-login (or similar)
    SS->>CS: WS module_request<br/>{ module:"auth", action:"login",<br/>  payload:{email,password} }
    Note over CS: projectKey は WS セッションから自動付与
    CS->>CS: composite auth_session 発行<br/>(projectKey も session に保存)
    CS-->>SS: { ticket, wsPath, wsUrl }
    SS-->>SF: { ticket, wsPath, wsUrl } (そのまま返す)
    end

    rect rgba(255,240,220,0.5)
    Note over U,CS: 経路B: ブラウザから直接 REST
    U->>CS: POST /api/auth/composite/login<br/>{ email, password }
    CS->>CS: composite auth_session 発行 (projectKey なし)
    CS-->>U: { ticket, wsPath }
    end

    Note over U,CW: 以降は両経路共通
    U->>CW: GET /auth/composite-ws?ticket=<ticket>
    CW->>R: GET auth_session:<ticket>
    CW-->>U: { type:"state", state:"pending_device" }
    U->>CW: { type:"device", payload: { machine, browser } }
    CW->>CW: identity-verification.checkDevice()
    alt 信頼済みデバイス
        CW-->>U: { type:"state", state:"authenticated" }
        CW-->>U: { type:"authenticated", authCode }
    else 未知デバイス → メール確認
        CW-->>U: { type:"state", state:"challenge_pending",<br/>  data:{ deviceToken, anomalies, emailMasked } }
        U->>U: メールで届いたコード入力
        U->>CW: { type:"verify_code", code:"123456" }
        CW->>CW: verifyChallenge() OK → trusted_devices INSERT
        CW-->>U: { type:"authenticated", authCode }
    end

    Note over CW,CS: authCode 発行と同時に projectKey が判明していれば<br/>ensureUserProjectRow → project_data_<key> に user 行確保
```

- 以降の WS は埋め込み SDK が担う。 `<CompositeLogin>` は authApi の応答に authCode / MFA が無く
  `wsUrl` (無ければ `wsPath`) があれば、 自分で `CompositeWsSession` を開いて fingerprint 送信 →
  確認コード画面 → authCode まで進める。 サービスの authApi は Cernere の応答をそのまま返すだけでよく、
  WS の実装・中継をサービス側に持たない。 `wsUrl` は `FRONTEND_URL` を基点にした絶対 URL
  (`server/src/auth/composite-ws-url.ts`)、 `wsPath` は Cernere と同じ host の画面向けの相対パス。
  どれにも当たらない応答はカードがエラーとして出す (黙って止まらない)。 SDK 0.5.0 から。
- `auth_session` Redis TTL: 10 分
- `device_challenge` Redis TTL: 10 分、最大 5 回試行
- `authCode` は project/origin/PKCE/用途を束縛する。サービスは `/api/auth/exchange` で自分向け `projectToken` だけを受け取る。Cr 自身だけが `/api/auth/exchange/self` で user token pair を受け取る。
- 経路A の `projectKey` は [user-project-row.md](user-project-row.md) の自動 row 初期化に使われる

### 5.1 埋め込み SDK のパスキー (WebAuthn) 経路

認証 UI の本流は埋め込み SDK `@ludiars/cernere-composite/ui` の `<CompositeLogin>` で、
Cernere 自身の `/login`・`/composite/login` も同じカードを描画する。 カードは利用側の
`authApi` に passkey 4 メソッドがあれば、 login タブで usernameless ceremony を自動起動し、
register タブで「パスキーでアカウント作成」 (name のみ必須、 email 任意) を第一候補にする。
WebAuthn の呼び出し (`navigator.credentials`) はカード側で行い、 利用側は begin/finish を
Cernere へ往復させるだけでよい。

| 段 | 経路A: project WS (`module:"auth"`) | 経路B: REST (Cernere 同一 origin) | 応答 |
|---|---|---|---|
| login begin | `action:"passkey-login-begin"` と binding | `POST /api/auth/passkey/composite-login-begin` と binding | `{ options, challengeOwner }` |
| login finish | `action:"passkey-login-finish"` `{ challengeOwner, response, ...binding }` | `POST /api/auth/passkey/composite-login-finish` と同じ body | `{ authCode }` |
| signup begin | 使用不可 (410)、Cr popup へ移動 | `POST /api/auth/passkey/signup-begin` `{}` (会場確認済みなら `{ venueChallengeId }`) | `{ signupId, options }` |
| signup finish | 使用不可 (410)、Cr popup へ移動 | `POST /api/auth/passkey/composite-signup-finish` `{ signupId, response, ...binding }` | `{ authCode }` |

binding はサービスでは `client_id, target, targetMode, state, code_challenge` (S256)、Cr self では
`code_challenge`。login begin と finish の用途・対象・PKCE・戻り先を challenge の記録と照合し、
変更も再利用も拒否する。署名の検証前に clientData から対象を選ばない。

- finish は JWT を返さず `authCode` を返す (password 経路と同じ契約)。 経路A では
  `ensureUserProjectRow` で `project_data_<key>` の行も確保する。
- 経路A の未認証 ceremony は、認証済み project WS に bind された `projectKey` 単位で
  レート制限する。サービスが payload で申告する接続元 IP は詐称可能なので受け付けない。
- **origin / RP ID**: サービス origin は管理者所有の project `composite_origins` に登録する。
  登録は管理画面 `/admin/services` のサービス詳細「ログインの戻り先」欄 (composite_origins と hub_url) で行う。
  同じ画面の「サービスの鍵」欄で client_secret を作り直せる (新しい鍵は 1 回だけ表示し、Excubitor の Vault に
  `<KEY>_CERNERE_CLIENT_ID` / `<KEY>_CERNERE_CLIENT_SECRET` として貼る)。
  expectedOrigin は challenge に束縛した対象サービスか hosted Cr の origin に限定する。
  global/self、signup、credential 登録は Cr 自身の署名 origin だけを受け付ける。
  service iframe の署名済 topOrigin も対象サービスと一致させる。`WEBAUTHN_RP_ID` は対象 origin の registrable suffix
  でなければならない。 別 eTLD+1 のサービスは埋め込みではなく `<CompositePasskeyPopup>`
  (Cernere origin で ceremony) を使う。
- `auth_mode=passkey` (`passkeyOnly`) ではパスワード導線と fingerprint 収集を行わない。

## 6. edge assertion (エッジ認証のバイパス)

**Status: Proposed** — 詳細は [../feature/edge-assertion-login.md](../feature/edge-assertion-login.md)。

Cloudflare Access など上流エッジで本人確認済みのアサーションを Cernere が検証し、
再ログイン無しで Cernere セッションを発行する経路。project WS 限定
(`module:"auth", action:"edge_assertion"`) で、REST は公開しない。

```mermaid
sequenceDiagram
    autonumber
    participant U as ブラウザ
    participant CF as Cloudflare Access
    participant SS as Hub (Corpus)
    participant CS as Cernere Server

    U->>CF: GET https://hub.example.com/
    CF->>SS: 転送 + Header: Cf-Access-Jwt-Assertion
    SS->>CS: WS { module:"auth", action:"edge_assertion",<br/>  payload:{ assertion } }
    CS->>CS: team JWKS で署名検証 / iss / aud / exp<br/>サービストークン拒否 / email ドメイン検査
    CS->>CS: edge_identities で user 解決<br/>(IdP subject → email の順。正本キーは email)<br/>未登録なら policy に従い link / 自動作成
    CS->>CS: issueAuthCode + ensureUserProjectRow
    CS-->>SS: { authCode }
    SS->>CS: POST /api/auth/exchange { code }
    CS-->>SS: { accessToken, refreshToken, user }
```

- 前提: Hub の origin が **CF 経由でしか到達できない**こと (直接到達可能ならヘッダ偽装で成りすまし可)
- Cernere は Hub の主張ではなく**生アサーションを自分で検証**する
- アカウントの正本キーは **email**。 IdP subject (custom OIDC claim、任意) を副次インデックスに
  持ち、 email 変更に追従する。 CF の `sub` は email 単位かつ削除→再追加で変わるため使わない
- 表示名の初期値は email の `@` より前。 ユーザが変更したら以後は自動上書きしない
- 退職者の個人データは無効化ではなく **削除**する (アドレス再利用時に前任者のアカウントを
  掴まないため)
- 端末本人確認 (identity-verification) は既定で省略。破壊的操作の passkey step-up は据え置き
- refresh 時もアサーション再提示を要求し、offboarding を最大 60 分で反映する

## 共通: トークン交換 (exchange)

```mermaid
sequenceDiagram
    participant SF as サービス SPA
    participant CS as Cernere Server
    participant R as Redis
    SF->>CS: POST /api/auth/exchange { code }
    CS->>R: GETDEL authcode:<code> (atomic one-time consume)
    CS-->>SF: { accessToken, refreshToken, user }
```

- 60 秒以内に exchange しないと失効
- `GETDEL` で取得と削除を原子的に行い、一度 exchange した code の再利用は 401

## 共通: kiosk 向け限定交換 (code/exchange)

共有端末 (Ostiarius kiosk) は生徒の refreshToken を受け取ってはならない。 生徒が立ち去った後も
30 日有効な資格情報が端末に残るため、 認可付きの限定交換口を分ける。

```mermaid
sequenceDiagram
    participant KS as kiosk (Ostiarius)
    participant CS as Cernere Server
    participant R as Redis
    participant DB as PostgreSQL
    KS->>CS: POST /api/auth/code/exchange { code }<br/>Authorization: Bearer {service token}
    CS->>CS: requireExportAuth (service / admin のみ)
    CS->>R: GETDEL authcode:<code> (atomic one-time consume)
    CS->>DB: DELETE refresh_sessions (未交付の refreshToken 行)
    CS-->>KS: { userId, accessToken, expiresIn: 900 }
```

- 認可必須。 無認可で叩ける `/api/auth/exchange` と違い、 service token (または admin) を要求する
- 返すのは `{ userId, accessToken, expiresIn }` のみ。 **refreshToken と user プロフィールは返さない**
- bearer token を含む応答には `Cache-Control: no-store` を付け、共有端末や中間キャッシュへ残さない
- `issueAuthCode` が先に作った `refresh_sessions` 行は交換時に削除する。 誰にも渡さない
  refreshToken の行を 30 日残さないため
- kiosk は受け取った accessToken (15 分) を同意記録 `POST /api/identity/face-consent` を
  生徒本人として打つためだけに使い、 端末へ保存しない

## 共通: refresh

```mermaid
sequenceDiagram
    participant C as クライアント
    participant CS as Cernere Server
    participant DB as PostgreSQL
    C->>CS: POST /api/auth/refresh { refreshToken }
    CS->>DB: SELECT refresh_sessions WHERE refresh_token
    CS->>CS: expiresAt チェック
    CS->>CS: 新しい accessToken/refreshToken 発行
    CS->>DB: refresh_sessions.refresh_token を新値に UPDATE (rotate)
    CS-->>C: { accessToken, refreshToken }
```

- refresh token は使用毎に rotate (使い回し検出のため)
- 期限切れは 401 → ユーザは再ログイン

## 共通: logout

```mermaid
sequenceDiagram
    participant C as クライアント
    participant CS as Cernere Server
    participant DB as PostgreSQL
    C->>CS: POST /api/auth/logout { refreshToken }
    CS->>DB: DELETE refresh_sessions WHERE refresh_token
    CS-->>C: 200 { message }
```

`accessToken` の即時無効化はしない (60 分 TTL で自然失効)。リアルタイム遮断が必要なら WS セッション側を `SessionExpired` に遷移させる ([security_design.md](security_design.md))。

## 共通: Action authentication (破壊的操作の step-up)

通常のログインと日常操作は access/refresh session だけで継続する。資格情報やデータを失う操作、
権限・秘密鍵に影響する操作だけは、実行直前に登録済み passkey で User Verification を行う。

1. `POST /api/auth/action/begin` に `{ action, resource, sessionId? }` を送る。
2. 返された WebAuthn options をOSの生体認証または端末PINで検証する。
3. `POST /api/auth/action/finish` に assertion を送り、短命の opaque `proof` を受け取る。
4. HTTP操作は `X-Cernere-Action-Proof`、WS操作は `action_proof` に proof を付ける。

proof は Redis にハッシュキーで保存し、ユーザ、HTTP access token またはWS session、action、resource
へ結び付ける。TTLは5分で、検証時は `GETDEL` により成功・失敗にかかわらず一度だけ消費する。
別操作・別対象・別セッションへの流用とリプレイは拒否する。

対象は passkey の追加/削除、OAuth アカウントの link/unlink、アカウント削除、組織削除、メンバー除外/権限変更、プロジェクト削除・
スキーマ変更・秘密鍵ローテーション、OIDC client の秘密鍵/redirect URI/無効化である。
ユーザがまだ passkey を1本も持たない場合の最初の登録だけはブートストラップとしてstep-upを免除し、
最後の1本の削除は拒否する。

## 7. Discord account link / unlink

An authenticated account posts `{ provider: "discord" }` to `/api/auth/link`
with its Bearer access token. Cernere creates a random state, returns the fixed
provider authorization URL, sets the HttpOnly `cernere_csrf_state` cookie for
600 seconds, and stores a structured `oauthlink:<state>` grant in Redis with the
same TTL. The callback requires
an exact cookie/state match before exchanging the code with Discord. It requests
only `identify`, stores `discord_id` and a display username, and discards the
access token. A Discord identity linked to another user redirects with
`linkError=discord_already_linked`. Discord-only signup is rejected: no
`/auth/discord/login` route exists, and a callback whose state has no
`oauthlink:` entry is refused.

The SPA uses the authenticated POST before navigating, so Google, password,
passkey, composite, and GitHub sessions can all start a link. The state cookie
binds the returned URL to the initiating browser: forwarding only the provider
URL to another browser cannot complete the callback. Link initiation is POST-only;
there is no credential-changing GET route that can bypass action authentication.

If the account already has a passkey, both link and unlink require a fresh
`oauth.link` / `oauth.unlink` action proof bound to the provider. Accounts with
no passkey follow the existing first-credential bootstrap rule; the server does
not pretend that a step-up method exists when none is registered.

The same Redis-backed handshake handles GitHub and Google linking. The link
target user id and provider are read only from `oauthlink:<state>`, never from
the state string itself. A direct callback client can choose its state/cookie,
so `link:<userId>` carries no authority without the authenticated Redis grant.

Link states are minted as `link:<uuid>`. The prefix is a marker with no
authority — forging it cannot link anything, because the callback still refuses
without a matching `oauthlink:<state>` entry. Its only purpose is fail-closed
routing: a `link:` callback whose Redis entry has expired (600 s) is rejected
with "Account link expired" instead of falling through to the ordinary sign-in
path, which would otherwise sign the user into — or newly create — the account
that owns the OAuth identity.

The structured grant binds both the target user and provider and relies on the
HttpOnly state cookie issued to that same browser. The callback consumes the
grant as soon as it resolves the target, so it cannot be replayed with another
code or moved to another provider callback. Legacy user-id-only grants are
rejected because they cannot prove the provider-specific action target.

`POST /api/auth/unlink` accepts `{ provider }`. GitHub and Google unlinking is
rejected with HTTP 409 when it would remove the last password, passkey, or other
OAuth login method. Discord can always be unlinked because it is not a login
method.

### 登録したブラウザーからの Composite ログイン

`CERNERE_DEVICE_SESSIONS_ENABLED` が有効で、Cernere が利用者の接続元 IP を判断できる配備で利用できる。信頼済みプロキシからの要求は、有効な転送元 IP が必要。migration 084 の適用後に有効化する。

利用者が端末登録を選ぶと、Cernere origin で ECDSA P-256 鍵を生成する。ブラウザーは取り出し不可の秘密鍵を IndexedDB に保存する。サービス向けパスキー認証の開始と完了で同じ公開鍵と PKCE 要求を照合し、本人確認とサービスへの同意が済んだ後、サーバーは device_credentials に端末 ID・公開鍵・プロジェクト・接続元 IP の鍵付きハッシュを保存する。サービスには端末の秘密鍵を渡さない。初回同意画面に遷移した場合は、同意後のログインで端末登録を行う。

登録端末でのログインは、同じプロジェクト・接続元 IP について、60 秒有効のランダムチャレンジを一回だけ消費し、登録鍵の署名を確認する。認可先、state、PKCE もこの要求に束縛する。認証時刻と MFA の根拠は元のパスキー本人確認から引き継ぐ。端末・元のパスキーの失効、資格変更、利用停止は通常の端末セッションと同じ検証を通る。端末の期限は既存の30日で、管理画面の端末セッションから失効できる。

識別単位は登録したブラウザープロファイル。Windows のハードウェア構成や TPM をリモート認証する方式ではない。保存領域を消した場合や、接続元 IP が変わった場合は、パスキーでログインして再登録する。
