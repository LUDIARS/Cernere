# Cernere サーバの C++ 移植 — 調査・棚卸しと対応表

> **Node 版は消した。** この文書は移植の記録として残す。`server/`、`frontend/`、`contracts/`、`native/tests/*.mjs` は、
> 消す前のコミット (`git log -- server`) にある。テストの値 (`native/tests/*_samples.hpp`、`native/tests/data/`) は、消す前に Node 版で作ったもので、今はそのファイルが元。

`server/` (TypeScript, 343 ファイル・約 33,400 行) を C++23 へ移す作業の正本。
LUDIARS の C++ 移植 (job `cpp-node-20261030`: Ingenium / Odeum / Curare / Discutere / Manus / Tirocinium) と同じ
方針・同じ依存で進める。移植の目的は **外から接続を受けるプロセスから npm の依存と Node 同梱部品を外すこと**
(脆弱性の受け口と常駐の V8 のメモリを減らす)。速度は目的ではない。

- C++ サーバ: `native/build/bin/cernere-server` (段階的に Node 版の経路を置き換える。§5)
- migration: `native/build/bin/cernere-migrate` (`migrations/*.sql` をそのまま、Node 版と同じ規則で適用)
- Node 版 (`server/`) は全経路の移植と切り替えが済むまで消さない。2 つは同じ Postgres / Redis を共有でき、
  同じ `JWT_SECRET` で発行・検証した JWT と Redis のセッション (`session:*` / `ustate:*`) を相互に読める。

> 規約との関係: AIFormat `RULE_TECH_STACK.md` はサーバを TypeScript としている。一方で 6 サービスが既に
> C++ (Lapilli native) へ移っており、`RULE_CODE_CPP.md` と Lapilli `spec/feature/native-common.md` がその
> 正本になっている。Cernere の C++ 化もこの前例に従う。RULE_TECH_STACK の文言の更新は人間の判断 (§7-1)。

---

## 0. 調査で確かめた事実

| 項目 | 確かめた内容 | 影響 |
|---|---|---|
| 規模 | `server/src` 343 ファイル / 約 33.4k 行。大きい順に auth 8.3k・http 5.3k・project 4.2k・ws 1.8k・db 1.6k・consent 1.6k・signup-fields 1.2k・federation 1.1k・vob 1.0k・oidc 0.9k。テストは vitest 216 ファイル・約 1,350 件 (DB / Redis は偽物) | 一度に置き換えず、段階 (§5) で受け口ごとに移す |
| 受け口 | uWebSockets.js 1 プロセス。HTTP 約 80 経路 (アクション分配を含む)、WS 3 本 (`/auth`・`/ws/project`・`/auth/composite-ws`。C++ 版は最後の 1 本を持たない)、workload 用の TLS 待受 (`CERNERE_WORKLOAD_TLS_PORT`)。詳細 §3 | Lapilli の HTTP サーバ (Boost.Beast) で HTTP と WS を同じポートに持つ。workload の TLS 待受は Asio SSL |
| `/auth` の WS モジュール | 24 モジュール・約 120 アクション (`commands.ts`)。破壊的なものは action proof (パスキーの使い捨て証明) を要求 | モジュール単位で `app/dispatch` に登録して移す。全部移した (知らないモジュールは Node 版と同じ 400) |
| DB | drizzle の query builder だけ (relational API 0 件)。静的 64 表 + 動的 `project_data_{slug}` 表。query の呼び出し約 525 か所、transaction 52、`FOR UPDATE` 20 以上、advisory lock 2、`SKIP LOCKED` 1 | 手書きの SQL + libpq の parameterized query。ORM は入れない |
| Redis | pub/sub・MULTI・pipeline なし。GET / SET (EX・PX・NX・KEEPTTL) / GETDEL / DEL / EVAL (Lua 6 本) / SCAN、接続時 AUTH・SELECT。鍵の種類は約 35 (§2.3) | RESP2 の同期クライアントを自前で持つ (`io/redis`)。hiredis は入れない |
| 暗号 | HS256 JWT・RS256 (OIDC id_token / JWKS、Google・Cloudflare の検証、GitHub App)・PASETO v4.public (Ed25519)・bcrypt (cost 12)・TOTP (HMAC-SHA1)・HKDF・AES-256-GCM・ECDH P-256・ECDSA P-256 (P1363 形式)・Ed25519 検証・SHA-256・乱数 | すべて OpenSSL 3 (`EVP_*`)。bcrypt だけは OpenSSL に無いので libxcrypt (`crypt_rn`、glibc の後継) に任せる。自前の暗号は書かない |
| WebAuthn | `@simplewebauthn/server` v13。登録は常に `attestationType:"none"`、`residentKey`/`userVerification` は required、アルゴリズムは既定 (EdDSA / ES256 / RS256)。MDS・ルート証明書の設定なし | CBOR (attestationObject・COSE_Key) と authData の解析を自前で持つ。受け付ける形式は `none` と `packed` の自己署名に絞る案 (§7-3) |
| メール | SES `SendEmail` (SDK) か nodemailer の SMTP。SNS (SMS) は設定項目だけで使われていない | **持たない** (2026-12-24 の決定、§4) |
| 外向き HTTP | GitHub / Google / Discord の OAuth、Google・Cloudflare の JWKS、Discord API、GitHub App、Excubitor Vault (loopback) | `Lapilli::net` の `fetch` (SSRF 判定・期限・上限つき) |
| 監視の注入 | `@ludiars/log-weaver` の `contract()` は observe モードの包み (挙動を変えない) が 19 ファイル 26 か所 | 移さない (C++ ではデバッグ時の assert か golden テストで代える) |
| ログ | `@ludiars/vestigium` (console の捕捉)、`logAuthEvent` (JSON 行 + 日付ファイル)、`operation_logs` 表 | `app/logging` (Portus の Vestigium 形式の書き出し)。Vestigium の C++ 版は読む側なので使わない。`operation_logs` への記録は dispatch に必ず入れる |
| 前例との違い | Tirocinium は Cernere の **利用側** (PASETO 検証・project WS のクライアント)。Cernere は **発行側** (JWT / PASETO / OIDC 署名・セッション管理) | Tirocinium の `core/paseto` (検証) に署名を足す。WebAuthn / bcrypt / TOTP / OIDC は前例がない新規部品 |
| Lorica の固定 | Lapilli native `ddb3a35` は Lorica `8ca65b8` に固定 (Lorica の main が `input_budget` の代入を削除したのに追随した版。それより前の Lapilli は `cab4f12` 固定で、Lorica の main とは組み合わせられなかった) | Cernere も `8ca65b8` (Lapilli 経由) に揃える |

## 1. 依存の棚卸し (移行前 → 判断)

`server/package.json` の本番依存。

| 直接依存 | 版 | 使い方 | 判断 | C++ での置き場所 |
|---|---|---|---|---|
| `uWebSockets.js` | 20.63.0 | `App` (HTTP + WS 3 本)、`SSLApp` (workload 待受) | 置き換え | `app/ws_server` (Lapilli の `lapilli::http::Server` と WebSocket。中身は Beast)、workload は `app/workload_listener` (Asio SSL) |
| `postgres` | 3.4.x | プール (max 10, idle 20 s)、`sql.unsafe`、migration 用の 1 接続 | 置き換え | `io/pg` (libpq プール)、`io/migrate` |
| `drizzle-orm` | 0.45 | query builder・transaction・`FOR UPDATE` | 置き換え | 手書きの SQL (各ドメインの `*_repo`) |
| `ioredis` | 5.x | 上の Redis 操作 | 置き換え | `io/redis` (RESP2) |
| `jsonwebtoken` | 9.x | HS256 の発行・検証、RS256 の発行 (OIDC) と検証 (Google / CF / edge) | 置き換え | `core/jwt` (HS256)、`core/rsa`・`core/rs256` (RS256) |
| `paseto` | 3.1.4 | v4.public の署名・検証 (kid footer、旧鍵の集合) | 置き換え | `core/paseto` (段階 2。Tirocinium の検証実装 + 署名) |
| `bcryptjs` | 3.x | client secret の hash (cost 12)・compare、旧パスワードの compare | 置き換え | `core/bcrypt` (段階 2。libxcrypt の `crypt_rn`、`$2a$`/`$2b$`/`$2y$`。bcryptjs と 1 文字も違わないことを golden で固定) |
| `@simplewebauthn/server` | 13.3 | 登録・認証の options 生成と検証 | 置き換え | `core/webauthn` + `core/cbor` (段階 3) |
| `zod` | 4.x | 入力検査 (57 ファイル、`.strict()` 94 か所) | 置き換え | 手書きの検査 (未知キーの拒否を保つ) |
| `@aws-sdk/client-ses` | 3.x | `SendEmail` 1 か所 | 対象外 | メールは送らない (§4) |
| `nodemailer` | 9.x | SMTP 送信 | 対象外 | 同上 |
| `uuid` | 13.x | 未使用 (`crypto.randomUUID` を使用) | 不要 | `core/uuid` (RAND_bytes の v4) |
| `@ludiars/vestigium` | file: | console の捕捉 | 置き換え | Portus の `VestigiumSink` (`app/logging`) |
| `@ludiars/log-weaver` | file: | observe の contract | 不要 | — |
| (Node 同梱) OpenSSL・llhttp・libuv・V8・ICU・undici など | Node 22 | — | 受け口から外す | — |

### 移行後の C++ 依存 (閉じた許可リスト)

| 依存 | 版 | 取得 |
|---|---|---|
| C++23 標準ライブラリ (`LUDIARS_CXX_STANDARD=23`。C++23 の機能は RULE_CODE_CPP §C1.7 の採否表で「採用」になるまで使わない) | GCC 13.3 | — |
| Boost (Asio / Beast、ヘッダのみ) | 1.87.0 | Lapilli の宣言 (`boost-1.87.0-b2-nodocs.zip` SHA256 `40efbb1f…0d42`) |
| nlohmann_json | 3.11.3 | Lapilli の宣言 (`json.tar.xz` SHA256 `d6c65aca…757d`) |
| OpenSSL 3 | システム (Ubuntu 24.04: 3.0.13) | `find_package(OpenSSL 3)` |
| libpq | システム (16.x) | `find_package(PostgreSQL)` |
| libxcrypt (`libcrypt`) | システム (Ubuntu 24.04: 4.4.36) | `find_library(crypt)`。bcrypt だけに使う (Linux。Windows には無い → §7-10) |
| Lorica | `bf6e494bb709b9c567e1f73c40968e35553dffe1` | Celeritas が求める、契約つきの版。Portus と Lapilli も同じものを使う |
| Celeritas | `5d125355e3b22c751a99a2fb29b551ed59417d58` | FetchContent か `-DFETCHCONTENT_SOURCE_DIR_CELERITAS`。サービス間の接続 (`src/wire`) だけが使う |
| Portus C++ | `32659970a4f9f148aab6de10033bbf2ea40adcc7` | FetchContent か `-DFETCHCONTENT_SOURCE_DIR_PORTUS=<checkout>`。HTTPS |
| Lapilli native | `33c28e78dea6d89ffecc83e1b7732b8b772da4bf` (HTTP サーバの WebSocket・複数アドレスの待受を含む) | FetchContent か `-DLAPILLI_SOURCE_DIR` |

hiredis・uWebSockets・ORM・CBOR / WebAuthn のライブラリは入れない (bcrypt は OS の libxcrypt を使う) (前例と同じ「外から取ってくるコードは入れない」)。

### C++ 化の方針 (2026-12-13 に決定)

- **Portus と Lorica は、サービスごとに必要なものを使う。**
  - Lorica は段階 1 から使っている (`Lorica::boundary` と `lorica_harden_target`)。
  - 外への HTTPS (OAuth・JWKS・Cloudflare。`app/outbound`) で Portus を採用。
    - `portus/net` (タイムアウト・リダイレクト禁止・証明書検証つきの HTTPS クライアント): OAuth のトークン交換、
      Google / GitHub / Cloudflare の JWKS 取得、Discord / GitHub App の呼び出し。
  - 段階 1 の HTTP / WS 待ち受け・Redis・libpq は Lapilli / Boost.Beast のまま置き換えない。
    Portus の WS 待ち受けは単一の poll ループなので、Cernere の常時接続 (最大 10000 本) には今の構成を残す。
- **画面を配る口は C++ に持つ** (`src/app/browser*`、`CERNERE_WEB_PORT`)。Node の配信 (`frontend/serve`) と同じく、公開してよい API と WebSocket だけを通す。中継はせず、同じサーバの経路へ直接渡す。設定しなければ開かない。画面は Portus の markup で組み立て、実行ファイルに入れて配る ([screens.md](../spec/feature/screens.md)、§7-5)。Gn は使っていないので要らない。移植作業はこのまま続ける。
- Portus を取り込むときの注意 (2026-12-14 更新):
  - Linux で `cpp/src/log/sink.cpp` が `'::augur' has not been declared` で止まる問題は、LUDIARS/Portus#6
    (main `0c68522`) で直った。原因は `05db79e` で入った Augur の include が `#ifdef _WIN32` の中にあったこと。
  - 2026-12-24 に `4db217d` と Lorica `8ca65b8` (Lapilli `33c28e7` と同じ) へ揃えた。libpq の部品
    (`PORTUS_WITH_POSTGRES`) は使わないので切る (DB は `io/pg`)。
  - CMake の `OVERRIDE_FIND_PACKAGE` で Portus の `find_package(Lorica 0.1 CONFIG)` を共通の Lorica に向ける。
    GCC Release では Portus だけ `-Os`。初回の `-O3` では同梱 Augur の日付整形に切り詰め警告が出た。
    警告オプションは維持。依存元のコードは変更しない。

## 2. 内部の仕組みの棚卸し

### 2.1 起動順 (index.ts / bootstrap.ts)

| # | Node 版 | C++ 版 |
|---|---|---|
| 0 | vestigium の install | `app/logging` の `FileLogs` (設定を読む前に作る) |
| 1 | `ensureEnv()` (DATABASE_URL・REDIS_URL・JWT_SECRET・OAuth・FRONTEND_URL が無ければ exit 1) | `app/config` の `load_config` (足りなければ起動拒否) |
| 2 | `assertRuntimeSecrets()` (JWT_SECRET 必須、端末セッションなら鍵) | 同上。`CERNERE_DEVICE_SESSIONS_ENABLED` が真なら `CERNERE_AUTH_SESSION_KEY` (base64url で 32 bytes) と `CERNERE_AUTH_SESSION_KEY_ID` を要求 |
| 3 | workload 待受の設定検査・LISTEN_HOST (本番では必須) | workload は `app/config` (Node 版と同じ文言)。LISTEN_HOST は同じ規則 (`core/client_ip`)。本番で未設定なら起動拒否 |
| 4 | `runMigrations()` | `io/migrate` (同じ規則。§2.4) |
| 5 | 顔の同意・失効の期限切れの整理 (起動時 1 回) | 段階 3 済 (365 日で失効指示、30 日を超えた指示を削除) |
| 6 | `redis.connect()`、OIDC 鍵の読み込み | Redis は起動時に PING。`app/oidc_keys` の `OidcKeys::load` (環境変数 → DB → 無ければ作る) |
| 7 | `listen` (各 host) と workload の TLS 待受 | `app/ws_server` |
| 8 | タイマー: 通知の outbox (5 s)、承認待ちのまとめ (15 min)、会場チャレンジの掃除 (1 h)、VOB token の掃除 (1 h) | 4 (済: `app/background.hpp` の `Periodic`。前の回が終わってから次の間隔を数える) |

### 2.2 `/auth` WS (移植済みの範囲は §5 段階 1)

- 資格情報は `Sec-WebSocket-Protocol: bearer, <jwt>` / `session, <id>` (値は echo せずスキーム名だけ返す)。
  `?token=` / `?session_id=` は非推奨の代替として当面受ける。
- 資格情報なしはゲスト: 接続元ごと 20・全体 2,000 (超えたら 429)、5 分で 1008 切断、1 メッセージ 16 KiB。
- 認証済み: `connected{session_id,user_state}` → 30 秒ごとに `ping{ts}` (その都度 Redis のセッションと
  失効状態を確かめ、無効なら 1008 "Session revoked")。`pong` で `ustate.lastPingAt` を更新。
- `module_request` → (action proof) → `dispatch` (セッション一致・`logged_in`・許可状態) → `module_response`
  か `error{code:"command_error"}`。全呼び出しを `operation_logs` に記録。
- `relay`: 自分のセッションと連携アカウント (account federation) のセッションにだけ届ける。
  他人宛ては `relay_forbidden`。
- 切断: 他に生きているセッションが無ければ `ustate.state = session_expired`。

### 2.3 Redis の鍵

| 鍵 | 操作 | 段階 |
|---|---|---|
| `session:{id}` | SET EX (寿命 = min(7 日, token の exp))、GET、DEL | 1 (済) |
| `ustate:{user}` | SET EX 7 日、GET (読んで書き戻す) | 1 (済) |
| `ratelimit:{key}` | EVAL (INCR + 初回 EXPIRE)、GET | 1 (済: `check_rate_limit` / `is_rate_limited` / `record_rate_limit_hit`) |
| `mfa-limit:*`・`mfa-ticket:*`・`mfa-setup:*`・`mfa-onsite*:*` | SET EX (NX)、GET、EVAL (比較して DEL ほか) | 2 |
| `oidc:req/code/at:*` | SET EX、GET、GETDEL | 3 (済) |
| `authcode:*`・`auth_session:*`・`composite-*:*`・`consent-ticket:*` | SET EX (NX / KEEPTTL)、GET、GETDEL、EVAL | 2〜3 (grant・session・operation・delegation・upload の到着券と予約) |
| `passkey:*`・`action-auth:challenge:*`・`action-proof:*`・`recovery-ceremony:*`・`device_challenge:*`・`composite:device:proof:*` | SET EX、GETDEL、DEL、SET KEEPTTL、EVAL | 3 |
| `oauthlink:*`・`googleoidc:*` (`edge:identity:*` は使わない、§4) | SET EX、GET、GETDEL、DEL | 3 (済) |
| `enterprise-session:*` | SET EX、GET、GETDEL、DEL | 4 (済) |
| `service-connect:*`・`operator-session:*` | SET EX、GET、GETDEL、DEL | C++ 版だけ ([自動接続](../spec/interface/service-connect.md)) |
| `federation:join:*` | SET PX (NX)、GET、GETDEL、DEL、EVAL | 3 済 |
| `mcp:oauth:*` | SET EX、GET、DEL、GETDEL | 3 (済) |
| `project_data:{user}:{project}` | GET、SET EX 300、DEL、SCAN MATCH + 複数 DEL | 2 |

GETDEL は Redis 6.2 以上が必要 (Node 版と同じ前提)。

### 2.4 migration

Node 版 (`db/migrate.ts` + `db/migration-files.ts`) と同じ規則:
`_migrations(version TEXT PRIMARY KEY, applied_at)`、旧 `_sqlx_migrations` の取り込み、ファイル名順、
文ごとに実行 (取引なし)、`42P07 / 42701 / 42710 / 42P06 / 42P04 / 23505 / 42P16` はスキップ、全文が通ったら記録。
文の分割は `'..'`・`".."`・`$tag$..$tag$`・`--`・入れ子の `/* */` を尊重する (`core/sql_split`)。
CLAUDE.md の表には `42P01` / `42704` もあるが、実装は意図して外している (テーブルの未作成を隠さない、
`migration-files.ts` のコメント)。C++ 版は実装に合わせた。表との食い違いは §7-6。

利用先サービスの登録状態を前提にする migration (GLab 統合の 075〜079) は、`CERNERE_MIGRATIONS_SKIP` で飛ばせる (§7-9 の決定)。
まとまりは `migrations/consumer-migrations.json` に書く (今は `glab` = 075〜079)。値はまとまりの名前か version のカンマ区切り。
飛ばしたものは適用せず `_migrations` にも記録しない。知らない名前・存在しない version は失敗にする。
Node 版 (`skippedMigrationsFromEnv`、`migrate` と `migrate:dry-run`) と C++ 版 (`io::skipped_migrations_from`、`cernere-migrate`) は同じ規則。
手順は `spec/setup/server-bootstrap.md`「新しい環境の migration」。

番号の重複を解くために改名した migration は `migrations/renamed-migrations.json` に旧 → 新で書く
(今は `061_workload_authority` → `087_workload_authority`。`061_di_impression_request_scope` と番号が重なっていた)。
ランナーは適用の前に `_migrations` の旧 version の記録を新 version へ移す (適用日時は引き継ぐ。新の記録が既にあれば旧を消すだけ)。
`migrate:dry-run` は DB を書き換えず、旧 version の記録を新 version の適用済みとみなす。Node 版と C++ 版で同じ規則。
087 は後ろの migration から参照されておらず、空の DB に新しい順で当てたスキーマは旧い順で当てたものと一致する (pg_dump で確認)。

## 3. 外から届く受け口の一覧 (移植の単位)

認証の記号: JWT = HS256 の利用者トークン、ProjTok = project の HS256 トークン、ToolTok、PASETO、
ExportAuth / ProjScope / ToolScope = サービス scope、Admin、Proof = action proof。★ = 破壊的。

### 3.1 HTTP

| 経路 | 認証 | 段階 |
|---|---|---|
| `GET /health` | なし | 1 (済) |
| 404 JSON・CORS (`FRONTEND_URL`、資格情報つき)・OPTIONS | — | 1 (済: 404 / OPTIONS) |
| `GET /api/auth/composite/allowed-origins` | なし | 4 (済) |
| `GET /.well-known/cernere-public-key` | なし | 2 (済) |
| `POST /api/auth/:action` (login [client/project credentials]・refresh★・logout★・verify・exchange★・me・link★/unlink★・composite-session-code・project-token・project-launch-credential★・service-token。register は 410) | 各種 | 2 (済: register・login・refresh・logout・verify・me・service-token・project-token・project-launch-credential。段階 3 で exchange・composite-session-code・unlink・link 済) |
| `GET /api/auth/me` | JWT | 2 (済) |
| `POST /api/auth/service/:action` (bind・check・revoke★・authorize・consume★・upload 系・delegate 系・identity 系) | ProjTok + PASETO | 3 (bind / check / revoke / authorize / consume・identity・delegate・upload の認可を移植) |
| `POST /api/auth/exchange/self`・`/api/auth/code/exchange` | Origin + PKCE / ExportAuth | 2 (済) |
| `POST /api/auth/composite/:action` (mfa-verify・mfa-send-code。login/register は 410) | MFA ticket | 3 (login / register / mfa-verify は 410、mfa-send-code は 404。§4 参照) |
| `/api/auth/mfa/*` (status・verify・onsite・manage・totp) | JWT / MFA ticket | 2 (済: status・verify・manage/begin (パスワード)・manage/verify・totp/*。action proof での manage/begin は段階 3 で移植済み。onsite/start は既発行券のみ。send-code・manage/send-code・email/* は持たない (404、§4)) |
| `POST /api/auth/passkey/:action` (signup・login・composite・device-register・recovery・device-proof・register・pairing・list・delete★・recovery-code) | 各種 + Proof | 3 (済: signup (会場内・外・V.O.B)・register・login の begin / finish、browser の composite-login / composite-signup-finish / device-proof、list、delete、device-link / register / pairing、管理者発行の recovery-begin / finish、本人の recovery-code-issue / status / begin / finish、recovery-confirm-begin / finish、recovery-request-cancel。残りは 501) |
| `POST /api/auth/action/:phase` | JWT (パスキー) | 3 (済: begin / finish) |
| `POST /api/auth/device/:action` | 端末 Cookie / JWT | 3 (browser の session / logout / list。revoke / revoke-all は 403 で WS を要求) |
| `/api/identity/face-consent*`・`face-revocations`・`roster` | JWT / ToolScope / ExportAuth | 3 済 |
| `/api/admin/onsite-kiosks*`・`/api/mfa/onsite/attestations`・`/api/auth/composite-onsite/*` | Admin / ProjScope / JWT | 3 (kiosk 管理・現地 MFA の署名受付済み。GLab の composite-onsite.available / begin / finish 対応) |
| `/api/auth/venue-registration/*` | なし / ProjScope | 3 (start・attestations・status・passkey/signup-finish での消費) |
| `POST /api/federation/:action` | なし / JWT + Proof | 3 (既存アカウント同士の参加・招待・主変更・脱退。新規端末は承認後に passkey/signup-finish で参加) |
| GET `/api/consent/ticket`・POST `/api/consent/decide` | 本人 JWT または browser ticket + 自社 Origin | 3 (project の入力項目付きも対応。OIDC の同意は `/api/auth/oidc/*` で扱う) |
| `/auth/{github,google,discord}/callback`・`/auth/{github,google}/login` (login は廃止済みで常にエラー) | OAuth state | 3 (済: `app/oauth_link`) |
| OIDC: `/.well-known/openid-configuration`・`oauth-authorization-server`・`jwks.json`、`/oidc/{authorize,token,register,introspect,revoke,userinfo}`、`/oidc/mcp/refresh/challenge`、`/api/auth/oidc/{request,approve,deny}` | client 認証 / Bearer / JWT | 3 (済: `app/oidc_http`・`app/oidc`・`app/mcp`) |
| `/api/admin/projects/schema-export`・`/api/auth/passkey/export` | ExportAuth | 3 済 (passkey/export は施設の所属者の分だけ。§4 の違いを参照) |
| `POST /api/discord/vob/interactions`・`GET /api/vob/shared-members` | Ed25519 署名 / ExportAuth | 4 (済) |
| `POST /api/glab/github/webhook` | GitHub HMAC | 4 (済) |
| `POST /api/workload/{token,introspect}` (TLS 待受だけ) | workload authority | 4 (済) |

### 3.2 WS

| 経路 | 内容 | 段階 |
|---|---|---|
| `/auth` 接続・ping/pong・relay・ゲスト枠 | §2.2 | 1 (済) |
| `/auth` ゲストの `auth.mfa-verify` / `mfa-send-code` (昇格) | MFA | **持たない** (廃止の案内を返す、§4) |
| `/auth` モジュール: `profile`・`user` (get/search/get_profile)・`organization`・`member`・`project_definition`・`org_project`・`managed_project` (読み出し)・`security_event`・`device_session`・`user_access` (本人) | 一般 | 2 (済: profile・user・security_event・user_access (decide は段階 3 で移植)・device_session.list (revoke / revoke_all は段階 3 で移植)・project_definition・org_project・managed_project の list / get。段階 3 で project_definition.delete・org_project.disable・managed_project.open_url / definition_history・organization・member の全操作も移植) |
| `/auth` モジュール: `login_alert`・`account_recovery`・`enterprise`・`discord_bot`・`oidc_client`・`oidc_keys`・`mcp_connector`・`mcp_grant`・`mcp_device`・`edge_idp`・`consent`・`signup_fields`・`workload_authority`・`glab_membership`・破壊的な `managed_project` / `user.delete_account` | 管理・Proof | 3〜4 (login_alert の全操作、project の consent.list / get / decide / revoke、signup_fields.for_return / save、user.delete_account、account_recovery.issue / revoke / freeze、managed_project.templates / get_template / register (新規) / update_schema / delete / rotate_secret、connections、本人データと module opt-out、oidc_client・oidc_keys・mcp_connector・mcp_grant・mcp_device・enterprise・discord_bot・glab_membership・workload_authority の全操作、OIDC client を含む consent を移植。edge_idp は持たない (§4)) |
| `/ws/project` (ProjTok、`request_id` つき要求、期限で 4001) | project 間の連携 (`managed_project.*`・`profile.*`・`auth.*`・`enterprise.*`・`voluptas_survey.*`・`managed_relay.*`) | 2 (済: 接続・認証・期限と credential 入れ替えでの 4001・ping・`managed_project.verify_token`。段階 3 で list_registrations・get_user_permissions・identity claim 正引き / 逆引き・profile.get / update・OAuth token の保存 / 取得 / 一覧 / 削除・user data の取得 / 保存 / 削除 / 一覧・managed_relay・voluptas_survey・update_schema・auth.passkey-login-begin / finish まで移した。login / register / mfa-verify / edge_assertion と passkey-signup は廃止応答 (mfa-send-code は持たない)。enterprise.* 済) |
| `/auth/composite-ws` (ticket、device) | 合成ログイン | **持たない** (404、§4) |

## 4. 安全の対応表 (既存の防御 → C++)

- `GET /api/admin/projects/schema-export` は実効管理者または現行世代の `project-schema:read` だけに許可。
  一覧は有効なもの、key 指定時は停止済みも対象。managed_projects の定義 4 項目に限定し、利用者のデータ行を読まない。
- `login_alert` の list は連携の有無と宛先の状態だけを返す。start は連携済みの Discord (`CERNERE_DISCORD_ALERT_BOT_TOKEN` の Bot の DM) に確認番号を送る。
  verify は共有 DB の未確認宛先について、利用者行をロックし連携先の一致と期限を再確認する。
  Node の誤入力時は試行回数更新と同じトランザクション内で例外を送出している。
  C++ は更新をコミットしてから拒否し、5 回で失効させる。確認番号は監査ログから除く。
  start と remove は利用者・WS セッション・チャネルに束縛した `login_alert.manage` が必要。
  有効化・削除の前に同じトランザクションで従来の通知先への outbox を記録する。

| 既存の防御 (TS) | 内容 | C++ |
|---|---|---|
| `auth/jwt.ts` verifyTypedClaims / verifyToken | HS256 のみ、tokenType・sub・整数の iat/exp (exp > iat)、role、authEpoch/mfaRevision の形、authentication の厳格な形 | `core/jwt` (`verify_hs256`・`check_user_access_claims`)。トークンは 16 KiB で先に切る |
| `auth/user-session-state.ts` assertUserSessionCurrent | 利用者が存在・locked でない・有効な role (連携の主)・authEpoch・mfaRevision・認証の revision が一致 | `app/user_session` (`assert_current`)。browser の deviceId は発行元 passkey、鍵 ID、期限、epoch、認証根拠も確認 |
| 失効と基盤障害の区別 | 失効は 401 (セッション削除)、DB 断は 503 のまま (恒久ログアウトに化けさせない) | `app/user_session` は `Revoked` と `DbError` を分けて投げ、`session_store::get_session` は前者だけを「無効」にする |
| `redis.ts` putSession / getSession | 寿命は token の exp で打ち切り、`authenticationVersion: 3` と authorization の一致、期限 | `app/session_store` (同じ JSON の形で読み書きするので Node 版と相互に読める) |
| WS の upgrade | 資格情報はサブプロトコル (値は echo しない)、ゲスト枠、1 MiB、idle 120 s | `app/ws_server` |
| ping ごとの再検証 | 30 秒ごとにセッションを確かめ、無効なら 1008 で切る | 同上 |
| relay の範囲 | 同じ利用者 (と連携アカウント) だけ | `app/session_registry` (`relay`) |
| `http/client-ip.ts` | CF-Connecting-IP は信頼するプロキシからだけ | `core/client_ip` |
| レート制限の原子性 | INCR + EXPIRE を 1 本の Lua で | `io/redis` の `check_rate_limit` (同じ Lua) |
| 送信の直列化 | ソケットごとに送信を直列化し、届ける直前に再検証 | Lapilli の WebSocket (接続ごとに並べた順に書く)。書き込み待ちは 1 接続 32 MiB までで、超えたら読んでいない相手として切る |
| 入力の上限 (Lorica) | — (Node 版は uWS の maxPayload だけ) | WS フレームは `lapilli::json::parse` の上限 (大きさ・要素数・深さ)、HTTP はヘッダ / 本文の上限 |

### Node 版との違い (意図したもの)

- **メールアドレスを使わない** (2026-12-24 の決定)。利用者のログインはパスキーだけで、メールは要らない。
  - 送らない: メールの MFA (`email/*`・`send-code`・`manage/send-code`・`mfa-send-code`)、合成ログインの端末確認の番号、
    Google に連携したアドレスへのログイン通知。`mfa_methods` に残る `email` は使える方式に数えない (保存された値は変えない)。
    端末確認は番号を届ける手段が無くなったので、確認が済んだ端末だけを通す。
  - 受け取らない: パスキーのログインに渡されたメール (無視する。応答は誰のメールでも同じ)、利用者の検索。
    Google / GitHub の連携は `email` の scope を求めず、Google の確認済みメールも保存しない。
    Google の別のアカウントに連携し直したときだけ、前のアカウントのアドレスを外す。
  - 出さない: `user.get`・`user.search`・組織のメンバー一覧。パスキーと Authenticator の表示名は `login`。
  - 登録済みの Google の通知先 (`login_alert_targets`) は残すが、一覧に出さず、通知も積まない。切り替えの前に Node 版が
    積んだ分は、送らずに失敗として閉じる。画面と Discord への通知は変わらない。
  - 渡さない: `/api/auth/me`・`verify`・`exchange`・パスキーのログインの応答と `profile.get` の `email` は、欄を残して
    **いつも `null`** にする (欄が無いと、SDK など応答を断る呼び出し元がある)。パスキーで登録した利用者は Node 版でも `null`。
    `profile.email` の権限の宣言は受け付け、同意も記録するが、値は空のまま。
  - **残している所**: OIDC の `email` / `cr_access_email` (登録された client を本番の設定で見てから決める)、DB の列と値。
- **ログインはパスキーだけ** (2026-12-24 の決定)。Node 版にはあり、C++ 版には無いログインの入口:
  - Cloudflare Access の assertion だけのログイン (`/ws/project` の `auth.edge_assertion`) と、その設定 (`/auth` の `edge_idp`)。
    Access が確かめたメールで利用者を見分ける入口で、Cernere のパスキーを通らない。
  - 廃止済みのパスワードの続きだった MFA のログイン: `/api/auth/mfa/verify`・`/api/auth/composite/mfa-verify`・
    `/ws/project` と ゲストの `auth.mfa-verify`・`/auth/composite-ws`。ゲストの接続が認証済みに変わることは無い。
  - 呼ぶと 410 `login_method_retired`。`edge_idp` は知らないモジュールの 400、`/auth/composite-ws` は未知のパスの 404。
    `edge_idp_bindings`・`edge_identities`・`trusted_devices` の表と値は変えない。利用者を消すと Node 版と同じく一緒に消える。
  - 残す: リカバリー QR・別の端末の QR・Discord からの登録・会場での登録 (どれも最後にパスキーを登録する)、
    サービスと道具の鍵、OIDC の提供側、MFA の設定と現地確認 (ログインした後の追加の確認)。
  - 残す: 企業認証 (`enterprise.*`)。**先に Cernere にパスキーでログインした本人**を、Access が OIDC で中継する。
    assertion にその認証の記録 (`cr_user_id`・`cr_auth_revision`・`auth_time`・`amr`) が無ければ通さず、メールでは対応付けない。
- `security_event.list` は、ログインだけに絞る `only` と、続きを読む `before` を受け、もっと古い物があるかを `more`、
  ログインの接続元を `ip` (migration 091 の列) で返す
  (画面の「ログイン履歴」が使う)。どちらも付けなければ、返す出来事は Node 版と同じ。
- 組織管理 (`app/commands_project`) は組織の作成と owner 登録を同時に確定する。所属ロールがある場合は
  システム権限より先に評価し、未知のロールは一覧・在席確認の権限に使わない。メール列は誰にも返さない。
  在席はこのプロセスの接続に限り、登録簿がなければ 501。降格・脱退後は同じ WS 接続でも毎回 DB の権限を再照合する。
- OAuth 解除 (`app/auth_http`) は有効なパスキーがない場合も proof を省略しない。本人・Bearer・事業者に
  結び付けた `oauth.unlink` を一回消費し、失効していない鍵があることとセッション世代を更新時に再検査する。
  Google / Discord は確認済み通知先への最後の通知を outbox に記録してから通知先を解除する。外部には送信しない。

- `module_request` / `relay` / `pong` の形が違う (例: `module` が文字列でない) フレームは `invalid_message`
  を返す。Node 版は型を見ずに進み、後段の例外で `command_error` になっていた。
- `?token=` での接続は Node 版と同じく受けるが、トークンは 16 KiB を超えたら読まずに拒否する。
- 未知のパスへの WS upgrade は 404 で断る。
- HTTP の読み書き・上限・keep-alive は Lapilli の `lapilli::http::Server` が受け持つ (`app/ws_server` は経路と接続の中身だけ)。
  ヘッダ 16 KiB 超は 431、本文 256 KiB 超は 413 で、本文は `{"error":"header_too_large"}` / `{"error":"payload_too_large"}`。
  形の壊れた要求は 400 (`{"error":"bad_request"}`)。応答は常に HTTP/1.1。HEAD には本文を付けない。
  upgrade を断る応答 (401 / 429 / 503 / 404) は送ったあと接続を閉じる。
- WS の握手の応答より前にフレームを送ってきた相手は切る (届いた分を取りこぼしたまま続けない)。
  Node 版と並べて動かす間は、リバースプロキシで経路ごとに振り分ける (§6)。
- `/auth` の upgrade でトークンを確かめる途中に DB が落ちていたら 503 で断る。Node 版は `resolveWsAuth` が
  `null` を返し、その接続をゲストとして受けていた (認証済みのつもりの利用者が黙ってゲストになる)。
- PASETO (`core/paseto`・`core/paseto_keys`): トークンは 16 KiB まで、base64url は正準形だけ、日時は `toISOString` の形だけを受ける。
  鍵の base64 も正準形だけを読み (`Buffer.from` は読めない文字を黙って飛ばす)、seed から作った公開鍵が
  `CERNERE_PASETO_PUBLIC_KEY` と違えば起動で失敗する (Node 版は確かめず、公開鍵では検証できないトークンを発行していた)。
  鍵を入れ替える間に全部の鍵で失敗したときは、Node 版と同じく最後に試した鍵の誤りを返す。
- bcrypt (`core/bcrypt`): 版なしの `$2$` は扱わない (bcryptjs の genSalt は `$2b$` しか作らない)。NUL を含むパスワードは
  hash が投げ compare は false (C の文字列で NUL の後ろが落ちて衝突するため)。形の違うハッシュの compare は例外でなく false。
- `POST /api/auth/:action` (`app/auth_http`):
  - 知らない action は Node 版と同じ 404 (`Unknown auth action: <a>`)。
  - 応答に `Cache-Control: no-store` を付ける (Node 版はこの経路に付けていなかった。トークンを返す応答なので付ける)。
  - 本文の値の型を確かめる。文字列であるはずの値 (`client_secret` など) が文字列でなければ、無いものとして 400 を返す。
    Node 版は型を見ずに進め、bcrypt や hash の例外で 500 になっていた。
  - 業務エラーの文言・status は Node 版 (`classifyError`) と同じ。DB / Redis の例外は文言を出さずに 500。
  - `verify`: DB / Redis の障害は 500 にする。Node 版はすべての例外を `{valid: false}` に潰していたので、
    一過性の障害が呼び出し側 (id-cache) には「トークン失効」に見えていた (`verifyToken` の注記と同じ理由)。
  - `GET /api/auth/me`: Node 版と同じく失敗を 401 + 文言で返す。DB / Redis の障害だけは文言を出さずに 500
    (Node 版は障害の文言をそのまま 401 で返していた)。
  - `project-token` は現地確認必須時に 403 `onsite_mfa_required` と 300 秒の券を返す。
    Node の本人・Bearer・project・施設要件との照合に加え、要件がある場合は登録済み hub との完全一致を必須にする。
    消費時は schema と本人セッションを再検査する。要件の不備は 503、要件を外した後の旧券は 403。
  - `project-launch-credential`: Node 版と同じ順 (発行元の認証 → 入力の検証 → target ごとの advisory lock の中で許可・
    target・同じ launch_id の行) で、文言・status も同じ。発行した結果の記録は `project.launch_credential.issued` の
    監査ログに出す (Node 版は開発時だけの devLog)。暗号化した secret だけを持つ移行前の行は secret-box で復号して照合し、
    一致すれば hash に置き換える (Node 版と同じ)。照合は定数時間。
  - PASETO の鍵の誤りは起動時の `ConfigError` (Node 版もモジュール読み込み時に例外で止まる)。
- `/auth` の本人向けモジュール (`app/commands_self`):
  - 移したモジュールで Node 版に無いアクションは Node 版と同じ 400 (`Unknown profile action: <a>` など)。
  - `device_session.revoke` は本人の端末だけを失効する。revoke_all は端末失効・auth_epoch と mfa_revision の更新・
    refresh session 削除・セキュリティイベントを一括で行う。browser への新規発行は有効化時の passkey ログインに限る。
  - `user.delete_account` は組織所有者を拒否し、施設への失効指示・監査の整理・連携の脱退と主の変更 / 解散・
    利用者削除を同一トランザクションで行う。組織削除・退会でも、Node が先に別途確定する施設失効を削除と一緒に確定する。
    member 操作は組織内の役割を system admin より優先し、本人の脱退以外では順位を照合する。
  - `profile.update`: `roleTitle` / `bio` が文字列でない、`expertise` / `hobbies` が文字列の配列でなければ 400。
    `profile.update_privacy`: 真偽値だけのオブジェクトでなければ 400。Node 版は型を見ずにそのまま列へ書いていた。
  - `user.get` / `user.get_profile`: `userId` が UUID の形でなければ 404 (`User not found`)。Node 版は Postgres の
    22P02 の文言をそのまま返していた。
  - `project_definition` / `org_project` (`app/commands_project`): Node 版が Postgres の文言をそのまま返していた場面を
    業務エラーにした。`code` の重複は 409、有効化済みの再有効化は 409、参照先 (組織・定義) が無ければ 404、
    UUID の形でない id は 404 (`update` は 0 行の更新と同じく `{ok: true}`)。
- `/ws/project` (`app/project_dispatch`・`app/project_registry`):
  - upgrade でトークンを確かめる途中に DB が落ちていたら 503 で断る (Node 版は 401 の `Invalid project token`)。
  - コマンドの DB / Redis の例外は `Project command failed` に置き換えて返す。Node 版は例外の文言をそのまま返していた。
    業務エラー (status 付き) の文言は Node 版と同じ。
  - 知らないコマンドは Node 版と同じ `Unknown command: <m>.<a> (project: <key>)`。
  - 接続の登録簿はプロセスの中だけ (Node 版と同じ)。複数台で動かすときの見え方も Node 版と同じく台ごと。
  - `get_user_permissions` は管理者の上限・同意宣言・保存済みの判断・後からの拒否を読み取る。認証、宣言更新、同意の決定は以下の対応範囲に限る。profile の公開範囲と identity claim の拒否は連携番号で評価し、値は主から読む。
    アバター URL は Lapilli が解釈できる HTTP(S) に限る。識別子に不正な値がある場合は DB 文言を公開しない。
  - `store_oauth_token` は project・user・provider の一意制約で UPSERT し、省略したトークンの暗号文をそのまま残す。
    日時は `core::parse_iso8601` の形式に限定し、metadata はオブジェクトだけを受け付ける。
- authCode の交換 (`app/auth_code`):
  - `exchange/self`・`code/exchange` の文言・status・順番は Node 版と同じ。`code/exchange` は Node 版と同じく
    `Cache-Control: no-store` と `Pragma: no-cache` を付ける。本文の上限は全体の HTTP 上限 (Node 版は 4 KiB)。
  - authCode の記録・PKCE・Composite の origin の規則は Node 版と同じ形 (Node と C++ が同じ Redis を見ても互いの code を交換できる)。
- secret-box (`core/secret_box`): 形は Node 版と同じ `v1:<iv>:<tag>:<ct>` (AES-256-GCM)。`CERNERE_SECRET_KEY` の誤りは
  起動時の `ConfigError` (Node 版は最初に使うときに例外)。鍵の base64 は正準形だけを読む。復号では iv 12 バイト・
  tag 16 バイトでなければ誤り (Node 版は短い tag も受けていた)。
- MFA (`app/mfa`):
  - 券 (`mfa-ticket:<sha256>`)・TOTP の設定中の秘密鍵・回数の枠は Node 版と同じ鍵と形 (Node と C++ が同じ
    Redis を見ても互いの券を使える)。snapshot・TOTP は Node 版と同じ値になることをテストで固定した。
  - 通知先登録は DB に保存された連携先 (Discord の id) を使う。Node との意図差として、配送成功後に
    宛先が変わっていないことを確認して照合値を設定する。失敗時は当該行を無効化し、確認番号を使えない状態に保つ。
    10 分、誤入力 5 回まで。
  - `onsite/start` は既発行の現地確認券に限定。再開始時は前の nonce と確認結果を無効にし、
    署名受付時に nonce・現在の券の原文・利用者・MFA revision・施設制約を再確認する。Redis で一度だけ確定。
    Node の assurance 順位判定に加え、high は face に限る。利用時にも署名時刻と確認時刻、端末の失効や更新を照合する。
    project-token と GLab の composite-onsite は接続済み。会場の LAN 確認を MFA として使わない。
  - `manage/begin` はパスワードと action proof の両方を受け付ける。
  - 本文の型は Node 版 (zod) と同じく厳格 (知らない鍵・型違い・長すぎる値は 400 `Invalid MFA request`)。
    501 はそのまま返し、業務エラーは `classifyError` と同じ status・文言、それ以外は 503 (`MFA is temporarily unavailable`)。
- WebAuthn (`core/webauthn`・`app/passkey`):
  - Node の登録 options が示す Ed25519 / ES256 / RS256 を OpenSSL 3 で検証する。登録は `none` と `packed` 自己署名だけ。
    それ以外・無効な登録は 400 `Passkey registration failed verification` に統一する (§7-3)。
    base64url は正準形、CBOR は長さ確定・深さと要素数を制限し、余剰バイトや公開鍵の重複ラベルを拒否する。
    RSA は 2048〜8192 bit。登録時は credential ID の一致と transports の型も検査する。
  - 登録 challenge は検証後、保存前に同じ値のときだけ Lua で消す。並行登録を防ぎ、DB 失敗時は begin からやり直す。
    action の counter 更新でも所有者・失効・旧値を再確認し、ログイン時は refresh session 発行まで同一トランザクションに含める。
    通知は出来事と同時に outbox に記録する。
  - action の応答も no-store。
    login の署名不一致は 401、action の検証失敗は 403。ライブラリ固有の検証例外の一部は開発時も固定文言にする。
  - HTTP と WS の binding で発行できる。消費側は MFA 管理・追加登録・passkey 削除・回復取消・連携とログイン通知先の削除・下記の WS 14 操作。他の未移植操作は開放しない。
- 同意と WS の再認証 (`app/consent`・`app/consent_flow`・`app/dispatch`):
  - `user_access.decide`・`project_definition.delete`・`org_project.disable`・`consent.decide`・`consent.revoke` と
    `user.delete_account`・`device_session.revoke / revoke_all`・`organization.delete`・`member.remove / update_role`・
    `managed_project.update_schema / delete / rotate_secret` はセッションと許可状態を
    確かめてから、ログインした本人・WS session・操作・対象に合う proof を一度だけ消費する。管理権限は別に照合する。
    不正な定義 / 組織 UUID は 404。proof と同意の入力値 (fields) を監査パラメータに残さない。
  - 利用許可の判断では UUID の大文字小文字を揃えて自己審査を拒否する。ロック時は並行して最後の管理者が
    失われないよう、有効な管理者の行も ID 順でロックする。状態変更・epoch 更新・監査・通知の記録を同じ
    トランザクションで行い、確定したら該当アカウントの既存 WS を 1008 で切る。
  - project の権限の保存先は連携番号。監査・拒否・module の退避と NULL 化・関連 OAuth トークンの削除を
    同一 DB トランザクションに含める。GET で表示した後も、判断時には現在の権限上限で絞る。
    ticket の版と宣言の版が違う許可は 409。Node は現在の宣言で再評価して進める。
    決定で GETDEL した後に保存が失敗した場合は再ログインが必要。戻り先の origin を ticket の binding と照合し、
    code 発行前に本人の epoch、サービス利用許可、登録 origin、PKCE challenge を確認する。応答は no-store。
  - service 向けの新規 code は off / warn でも同意必須。project WS の passkey ログインで発行前に確認する。
    ダッシュボードの open_url は登録済みの URL だけを返す。
- サービスの入力項目 (`app/signup_fields`):
  - 保存済みの宣言を読み、本人の連携番号で自 project と共有元を解決する。許可待ちでも for_return / save は本人用に限って使える。
    共有元は現在の readwrite 許可と列・module 範囲を確認し、外れた列は表示も保存もしない。
    共有元の定義は FOR SHARE、本人の既存行は FOR UPDATE で確保する。入力値と returnTo は操作ログに残さない。
  - 同意時は今回の許可 / 拒否を反映した項目を検査する。未入力の必須や値の誤りは GETDEL 前に HTTP 422 または
    WS の fieldErrors で返す。同意・既読の版と列・各 project の値を同じトランザクションで書く。
    単独の signup_fields.save は既読の版を進めない。値の保存時は関係する project_data のキャッシュを消す。
  - 不正な宣言、型の不一致や条件の不整合は 501。Node が未宣言とみなす形の誤りも通さない。
    列名は user data と同じ ASCII 63 バイトまで。Node が未入力に置き換える DB 読み出し失敗は処理を止める。
- 定義更新 (`app/project_schema`):
  - /auth は管理者と proof を要求する。/ws/project は接続先の key に固定し、管理者所有の 9 項目を取り除く。
    省略時の設定を保持し、合成後の consent の権限上限・版、今回提出した signup_fields の版・列・共有許可を確認する。
    形の誤りは zod の全 issue を再現せず固定の 400 にする。重複列・重複選択肢も宣言の形の誤りとして扱う。
  - 列型と識別子を限定し、既定値を型別に検査する。既存の物理型との不一致・内部列名は 400。
    既存列の削除は _deleted のみ。Node の更新前後の比較に代えて managed_projects を FOR UPDATE で直列化し、
    テーブル作成・列追加・定義保存・履歴を同時に確定する。確定後に project_data:*:<key> を消す。
    秘密値は UUID を一度だけ返し、bcrypt cost 12 の hash を保存する。無効化・秘密値変更とも世代は Node 同様に据え置く。
- project WS の passkey ログイン:
  - 登録済み hub / target、接続先 project、PKCE と用途を challenge に結び付ける。clientIp は project 内の追加の制限だけに使う。
    kiosk は専用 scope が必要。service は同意が必要なら ticket だけを返す。利用者行の初期化に失敗した場合は
    Node の警告のみの処理と異なり発行を止める。未対応の端末登録・現地 MFA は拒否し、公開エラーを限定する。
    端末公開鍵の登録・proof は browser REST に限定し、project WS からは受け付けない。
- サービス (`app/service`):
  - 認可コードを利用者 JWT と分離し、登録 hub 宛ての PASETO と 900 秒の grant を発行する。
    現在の project 世代、元の本人セッション、連携番号、role、同意日時、identity.basic を毎回確認する。
    現地 MFA が必要な project では下記の GLab 経路で確認したコードと grant だけを許す。セッション失効は Redis に元の有効期限まで残す。
    操作 permit は requestId を予約し、対象と内容を含む JSON の SHA-256 に結び付けて 30 秒、GETDEL で一度だけ消費する。
  - identity 系の 4 操作は明示同意と定義済みのリスク区分も必須。操作対象は元のアカウントに限定する。
  - サービス間委任では双方の世代、hub、同意、操作の許可とリスクを再検査。30 秒以内の操作証明に
    method・正規化済み path と resource・本文とヘッダーの digest・requestId を結び付ける。
    宛先の同意失効・基本権限不足は 403。未対応の現地確認が必要な宛先には委任しない。
    upload は important に限定し、到着券と受付後の receipt を分ける。バイト数と秒数の上限は縮小のみ。
    完了・取消の receipt は形式検査後に GETDEL し、後続の照合失敗でも再利用させない。転送本体は宛先が扱う。
- 現地端末・会場確認 (`app/onsite`):
  - 登録は本人と連携先が active の管理者に限定し、Ed25519 の SPKI 公開鍵だけを保存する。秘密鍵からの変換、
    query や fragment の空の区切り、バックスラッシュを含む LAN URL は拒否。失効済み ID は再登録不可。
  - project の資格情報と scope、端末の行を共有ロック下で照合する。署名の base64url は正準形だけを許す。
    登録用は purpose=registration・sub=null・lan/network・組織に対応する施設が必須。nonce の SHA-256 を
    5 分間有効とし、確認済みへの更新は一度だけ。期限から 24 時間を過ぎた行は毎時回収する。
    status は状態だけを返す。
  - signup-begin は名前などを取らず、接続元・広域・全体の枠で制限。finish は会場券の事前照合後に
    Redis の登録 ceremony を GETDEL する。無効券は 422。期限切れ・消費済みの ceremony は明示的に 400。
    会場券を指定しない場合は pending のまま。指定時は端末の更新・失効と組織を再検査し、券消費、利用者、
    passkey、member、許可記録と refresh session を同一トランザクションに入れる。引き継ぎとは併用不可。
  - composite-onsite は自社 Origin と本人の有効なセッション、GLab の明示的な要件、登録宛先、PKCE が必要。
    Node と同じ配列の SHA-256 で bearer・client・target・mode・state・challenge を券に束縛。
    サービスの既存認可コードだけでは現地確認の有無が区別できないため、C++ は認可コードの binding と grant に
    onsiteVerification を追加。本人・epoch・MFA revision・要件・hub・資格情報世代を交換時とサービス利用時に照合。
    現地確認を要求する経路でこの情報が落ちた場合も拒否する。
- 管理プロジェクト (`app/commands_project`・`app/consent_flow`・`app/project_schema`):
  - 管理者の新規登録は slug の割当て、定義検査、テーブル作成、履歴を同じトランザクションにまとめる。
    既存の物理テーブルを流用しない。Node が CREATE 後に列を数えるため、初回応答も tableCreated=false・columnsAdded=[]。
    clientSecret は成功応答のみに含める。無効にした project の再登録は Node と同じく有効へ戻す: 資格情報と保存済みの列は変えず、定義は丸ごと置き換える。
    テンプレートは Node の projectDefinitionSchema で検査した配布時点の 5 件と既定値を埋め込む。
    実行時にリクエストの key からパスを構築しない。更新時は `tests/service_templates.mjs` で再生成する。
  - my_data / my_data_all / overview は現行のサービス利用許可と連携番号を照合。DB を直接読み、
    Node の SELECT * で返り得る退避値・削除済み列・未宣言の列は本人画面にも出さない。
    module opt-out は記録、対象列の退避・消去、OAuth 保存行の削除を同じトランザクションに含める。
    解除時は復元しない。connections はプロセス内の現在の接続情報に限る。
- 連携 (`app/federation_http`):
  - 新規端末は一致番号と要求に結び付けた操作証明で承認し、端末の秘密値を照合して一度だけ登録する。
    C++ は承認時の権限、認証世代、MFA 版、連携先と版を `approvalState` に保存し、端末に紐づく承認は端末の有効性も再検査する。
    Node などで既に承認され、この記録がない要求は 409。新しい要求を C++ で承認し直す。期限切れの例外は Node の STATUS_TEXT と同じく HTTP 500、code は `federation_join_expired`。
    参加と登録は同じ DB トランザクション。登録失敗時は自身の Redis 予約だけを解放し、検証に使った challenge は戻さない。
  - 招待と要求は 600 秒。Redis の更新時に元のレコードを比較し、有効期限を延長しない。承認・参加の操作証明を分ける。
    DB で参加、主の交代、脱退、監査と通知を同じトランザクションで処理する。
    サービス利用先の表示は DB の値を直接読み、名称は UTF-8 順。Node の localeCompare と順序が異なる場合がある。
- 顔認証の同意と施設名簿 (`app/identity`):
  - 同意の変更と監査を同じトランザクションに含める。失効の集計には更新された行を使う。
    失効指示の since は ISO 日時のみ。名簿は権限確認後に頭文字、番号末尾、所属 role を返す。画像や特徴量は扱わない。
- 端末・復旧 (`app/device`・`app/pairing`・`app/recovery`):
  - browser REST の composite-login は認証器の署名を出所・宛先・state・S256・端末公開鍵に束縛する。
    Cernere 自身または登録されたサービスに限定。Origin の省略、browser からの kiosk 指定、現地確認必須の
    project への直接ログインを拒否。composite-signup-finish は自社 Origin のみ。登録確定後の後続処理失敗は
    作成済みの案内を 409 で返す。JWT や refresh session は自社向け code 交換前には発行しない。
  - 端末 PoP は設定された Origin、信頼する proxy からの正規の転送 IP または直接接続元 IP が必要。
    loopback と転送 IP の重複は拒否する。Node と同じ master 鍵の HMAC で IP をタグ化する。
    P-256 SPKI の正準形・曲線上の点を検査。60 秒の nonce を GETDEL して P1363 の署名を検証する。
    同意、交換、利用時も端末・元の passkey・世代・有効期限・project を検査する。
  - browser のみ。native および proof 付きの端末行は Cookie / JWT で受け付けない。
    パスキーのカウンタ更新、端末登録、JWT 発行は同一トランザクション。更新時には利用者、端末の順にロックする。
  - ペアリング候補は一致番号と操作証明による承認までログイン不可。管理者発行の復旧許可は発行者の権限と認証状態を再検査する。
  - 端末の proof を、外部の本人確認 (企業認証) の代わりにしない。
  - 本人用 QR (`app/self_recovery`) は専用の `CERNERE_RECOVERY_CODE_KEY` (32 バイトを base64url 化) と
    `CERNERE_RECOVERY_CODE_KEY_ID` が必要。両方未設定なら発行・登録・確定は 501、片方だけなら起動拒否。照会・取消は利用可能。
    C++ では本人または連携後の権限が admin、あるいは locked の場合は発行から拒否。初回猶予以外の発行と取消に操作証明が必要。
    再発行は旧コードと未完了要求・候補を失効させる。保留中に同一コードで再度開始すると、これらを失効させて 409 を返す。候補登録は 202、24 時間後に本人確認付き署名、凍結、所有者と世代を再検査する。
    確定時はコード消費、候補の昇格、旧鍵・端末・refresh session の失効、世代更新、新セッションと監査を一括で記録する。
- OIDC と MCP OAuth (`app/oidc*`・`app/mcp`・`app/enterprise_policy`・`core/rsa`・`core/mcp_challenge`):
  - Redis の記録 (`oidc:req/code/at:*`・`mcp:oauth:*`) は Node と同じ形・期限。HMAC の鍵の導き方も同じなので、
    並行稼働の間は互いの認可要求・コード・token・端末確認を受け取れる。
  - 署名鍵は Node と同じく 環境変数 → DB の順。環境変数の誤り (読めない PEM、kid の重複、暗号化された PEM) は起動時の
    `ConfigError`。2048 bit 未満の RSA は起動時に断る (jsonwebtoken は署名するときに断る)。DB の鍵ストアが使えないときは
    Node と同じく警告して OIDC だけを無効にする (503 `oidc_disabled`)。JWKS は必ず秘密鍵から作る。
  - `redirect_uri` は http(s) だけで、http は localhost / 127.0.0.1 に限る (Node と同じ)。配列に文字列以外があれば 400
    (Node は文字列に直していた)。ASCII でない host は Lapilli の URL が受けないので 400 (Punycode で書く)。
  - `/api/auth/oidc/request` は、token が無効なら 401、業務エラーはその status で返す (Node はどちらも 500)。
    同意の画面へ返す DB / Redis の障害と、authorize の画面の障害は文言を伏せて 500 (Node は例外の文言をそのまま 400 / 500 で返していた)。
  - `/oidc/token` で DB が落ちていたら 500 `server_error` (Node は失効の確認中の障害を `invalid_grant` にしていて、
    RP に恒久的な失敗と伝わっていた)。
  - 要求の id・コード・access token は base64url 32 文字の形だけを Redis で引く。
  - `/auth` の mcp_* の入力の誤りは 400 `Invalid <項目>` (Node は zod の issue の JSON をそのまま返していた)。
  - 企業接続 (`enterprise_connections`) を持つ client は、承認・交換・userinfo のたびに接続の版・所属・役割・認証の新しさを
    確かめ直す。企業接続の登録 (`enterprise` モジュール) と Cloudflare の assertion の検証は段階 4。
- アカウント連携 (`app/oauth_link`・`app/google_oidc`・`app/signing_keys`・`app/outbound`):
  - Redis の記録は Node と同じ鍵・期限で、開始と callback を別の版が受けても続けられる。`oauthlink:*` には開始時の
    `authEpoch` を足した (Node は読み飛ばす)。開始から callback までに全端末の無効化・ロック・削除があれば連携しない (Node は書いていた)。
  - 記録は、事業者が一致すると確かめたあと DEL が 1 件だったときだけ使う。同時に届いた 2 本のうち 1 本しか進まない。
  - 他の利用者との重複は利用者の行をロックしたトランザクションの中で確かめ、一意制約に当たった場合も同じ案内にする。
  - 失敗の案内は Node と同じ文言。DB や Redis の障害は `Account linking failed; please start again` にする
    (Node は GitHub / Discord で例外の文言をそのまま URL に載せていた)。設定の無い事業者は 503 (Node は 500)。
  - 事業者の access token は、ヘッダに入れてよい文字だけを受ける。読めない escape の cookie は state の不一致として扱う。
  - Google の鍵は Node と同じ条件 (32 本まで・RSA 2048 bit 以上・max-age から age を引いて最長 1 時間・取り直しは 1 分に 1 回)。
- ログイン通知の配送 (`app/notify`):
  - 借用 (60 秒)・20 行ずつ・10 回まで・待ち時間・宛先の停止の印は Node 版と同じで、同じ表を Node 版のプロセスと分け合っても
    同じ行は 1 回だけ借りられる。ただし画面への即時表示 (`relay`) は借りたプロセスに繋がっているセッションにだけ届く
    (Node 版を 2 つ動かしたときと同じ)。審査待ちのまとめは最後に知らせた時刻をプロセスごとに持つので、並行稼働の間は
    両方から 1 通ずつ届くことがある。
  - Discord の `Retry-After` は 24 時間を上限にする。DM の channel の id は Discord の ID の形だけを次の URL に使う。
  - 宛先の追加は Discord でも、相手が受け付けてから照合値を書く (Google と同じ)。相手の都合の失敗は Node 版と同じ文言、
    それ以外の通信の失敗は決まった文言だけを返す。
- GLab の在籍と GitHub 連携 (`app/glab`):
  - 記録・遷移・チームの操作の順番・webhook の判定は Node 版と同じ。区分の変更は同じ人について 1 つずつ行う
    (Node 版は同時の変更で両方が通り得る)。
  - GitHub に届かなかったときの記録の文言は `GitHub could not be reached` に、使えない秘密鍵は `GitHub App private key is not usable` に固定する
    (Node 版は実行環境の例外の文言)。App の鍵は 2048 bit 以上に限る。
  - 本文の上限は受け口全体の 256 KiB (Node 版はこの経路だけ 1 MiB)。使う `repository` の出来事は数 KiB で、超えるのは無視する種類の出来事だけ。
- workload の権限 (`app/workload`・`app/workload_listener`):
  - TLS は 1.2 以上に限り、圧縮は使わない (Node 版は OpenSSL の既定)。証明書か鍵が読めない・待ち受けられないときは起動しない (Node 版と同じ)。
  - 専用の 4 本のスレッドで受け、同時の接続は 256 本まで、待ち時間は 30 秒まで。本文の上限は Node 版と同じ 16 KiB。
  - 管理の知らないアクションは、管理者かどうかを見る前に 400 (Node 版は管理者でなければ 403)。
- 記録 (`core/log`・`app/logging`):
  - 置き場所と形は Node 版と同じ: `VESTIGIUM_LOGS_DIR` (無ければ `./logs`) の `cernere/YYYY-MM-DD.jsonl` に全部の行 (14 日で消す)、
    `LOG_DIR` (無ければ `./logs`) の `auth-YYYY-MM-DD.log` に認証の出来事 (`LOG_AUTH_FILE=false` で書かない)。同じ場所なら両版の行が同じファイルに並ぶ。
  - 書き込みに失敗している間の知らせは 1 回だけ (Node 版は行ごと)。
  - 開発時だけの詳しい記録 (`CERNERE_DEV_LOG`) は移していない。
- 運用の道具 (`cernere-admin`。`app/operator_tools`): `server/scripts/` の道具を 1 つの実行ファイルにまとめた。
  - `grant-admin`・`register-project`・`rotate-project-secret`・`grant-data-sharing`・`register-oidc-client`。足りない DATABASE_URL / REDIS_URL を
    同じ PC の Excubitor から受け取る規則と、秘密を Vault にだけ渡す規則は Node 版と同じ。
  - Vault への配送は DB の取引の最後に行う (Node 版は DB に書く前)。届かなければ DB は変わらず、定義の誤りで Vault だけが変わることも無い。
  - 引数は全部の操作で厳しく見る (知らない名前・重なり・値の無い名前は使い方を出して終わる)。入力の誤りの理由は画面に出す。
  - `register-service-key`・`revoke-service-key`・`allow-service-link`・`list-service-links` は C++ 版で足した (Node 版に無い)。
  - `export-data`・`import-data` (`app/site_data`): 拠点の間のデータ移行の道具。bundle の形・手順・設定・失敗の種類は Node 版と同じで、互いのファイルを読める。
    書き出すファイルは本人だけが読める (0600)。Excubitor が呼ぶ入口 (`scripts/site/*-data.mjs`) は Node 版のまま。切り替えるときに `cernere-admin` へ向ける。
- `GET /api/auth/composite/allowed-origins`: origin は project の key の順に並べる (Node 版は DB の並びのまま)。
- 利用者の状態 (`ustate:*`): 切断と同時に始まった接続を `session_expired` で上書きしない。Node 版は読んでから書くまでの間に新しい接続が始まると、
  その接続の要求が全部断られることがある (ping の時刻の更新も同じ)。
- 送り先の origin の判定で、`blob:` の URL は受けない (Node 版は、中の origin が登録済みなら受ける)。
- `GET /api/auth/passkey/export` は `facilityId` (組織の UUID) を必須にした。その施設の所属者の、失効していない公開鍵だけを返す。
  Node 版は `facilityId` が無いと全員分を返す。無い施設は 404 (Node 版は空の一覧)、応答に `facilityId` を足した (その施設の全部、の印)。
- `CERNERE_IDENTITY_VERIFICATION_DISABLED` (開発用に本人確認を飛ばす) は移していない。設定しても効かない。
- V.O.B の登録 (`app/vob`・`app/vob_settings`):
  - 判定の順番・文面・トークンの形・表の使い方は Node 版と同じ。Bot のトークンの暗号文は互いに読める。
  - 管理者への知らせは 1 本のスレッドで順に送り、待ち行列は 256 件まで (あふれた分は記録して捨てる)。Node 版は上限なしに並行して送る。
  - 本文が 16 KiB を超える要求は 400 (Node 版と同じ文言)。
- 企業認証 (`app/enterprise_admin`・`app/enterprise_session`・`app/enterprise_policy`):
  - `ces_` token の記録 (`enterprise-session:*`)・期限・照合する事実は Node と同じで、互いの token を使える。
    assertion の検証は、期限 (6 時間) の切れた Cloudflare の鍵を使わない (鍵を取れない間は断る)。
  - team か組織が変わったときは、対応付けと一緒に確定前の提案も消す (Node は提案を残していた)。
  - 接続の同時の新規保存は片方が 409 (Node は 503)。知らない `enterprise.*` の操作は一般の `Unknown command` の文言で断る。
- `/ws/project` の user data は対象 project の定義と共有許可を同じトランザクションで読み、定義を FOR SHARE で固定する。
  列名は ASCII 63 バイトまでで管理列を除き、一覧は予約語の一部も拒否する。保存は object、activeAt.at は ISO 8601 に限定する。
  get の SQL 失敗は null に丸めずコマンド失敗とする。個別取得・保存の module 拒否は従来の module: に加え
  consent:user_data.module: も見る。一覧は Node と同じく identity claim の拒否を反映するが、module 単位のマスクはしない。
  relay の endpoint と一回限りの challenge (60 秒) はプロセス内の dispatcher が保持し、相手先に接続しない。
- サーバを止めるとき (`WsServer::stop`) は生きている接続をすべて切り、後始末 (`ustate` を `session_expired` に
  するところまで) が済むのを最大 5 秒待ってから止める。止めた後に待ち行列に残った handler (閉じた acceptor の
  accept の完了など) も流し切る (残すと handler → Impl → io_context の循環で解放されない)。

## 5. 段階 (移植の順番)

| 段階 | 範囲 | 状態 |
|---|---|---|
| 0 | 調査・棚卸し (この文書)・ビルド基盤 (CMake・Lapilli・Lorica)・テスト枠 | ✅ |
| 1 | 設定・JWT HS256・Redis (RESP2)・libpq プール・migration ランナー (`cernere-migrate`)・`/auth` WS の接続 / ping・pong / ゲスト枠 / relay / dispatch の骨組み・`operation_logs`・`/health`・404 | ✅ (このコミット) |
| 2 | ✅ PASETO v4.public (署名 + 検証 + 鍵の読み込み・入れ替え)・✅ bcrypt・`/api/auth/*` (✅ register・✅ login・✅ refresh・✅ logout・✅ verify・✅ me・✅ `/.well-known/cernere-public-key`・✅ service-token・✅ project-token (onsite MFA の project を除く)・✅ project-launch-credential・✅ exchange/self・✅ code/exchange)・✅ secret-box・MFA (✅ TOTP・✅ REST の設定と管理。MFA でのログインは持たない、§4)・`/ws/project` (✅ 接続・認証・4001・verify_token)・一般の `/auth` モジュール (✅ profile・✅ user (delete_account を除く)・✅ security_event・✅ user_access (decide を除く)・✅ device_session.list・✅ project_definition・✅ org_project・✅ managed_project の読み出し) | ✅ (consent・federation・passkey を土台にする部分は 3 へ移した: `/ws/project` の残りのコマンド・composite の MFA・端末セッション) |
| 3 | WebAuthn (CBOR・COSE・passkey 全経路・action proof)・端末セッション (`/api/auth/device/*` と `deviceId` つきのトークン)・`/ws/project` の残りのコマンド・OIDC プロバイダ (RS256・JWKS・MCP OAuth)・federation・consent (と、その上に立つ `/api/auth/exchange`・`/api/auth/service/*`)・identity / face・onsite / venue・composite-ws・OAuth 連携・管理モジュール | ✅ パスキーの一括出力 (§5.3 の判断待ち) を除く (WebAuthn 基盤・通常の登録 / ログイン・一覧 / 削除・action proof・MFA 管理済み。browser 端末・ペアリング・管理者復旧・本人用 QR 復旧・service・連携・顔の同意・project WS・OIDC と MCP OAuth は §3 と §4 の範囲まで) |
| 4 | VOB (Discord)・GLab (GitHub App / webhook)・workload の TLS 待受・enterprise (Cloudflare Access)・通知の outbox と定期処理・Vestigium C++・切り替えと Node 版の撤去 | ✅ 移植の分 (enterprise・通知・VOB・GLab・workload・Vestigium・運用の道具)。切り替えと撤去は K.M. の判断 |

各段階で、対応する vitest のテストを ctest に移す (段階 1 で移したものは §5.1)。

### 5.1 テストの対応 (段階 1)

| TS のテスト | C++ のテスト | 備考 |
|---|---|---|
| `tests/db/glab-consolidation-migration.test.ts`・`migration-dry-run.test.ts` など (`splitStatements` / `isIgnorableMigrationError` を使うもの) | `core_sql_split_tests` | 引用符・dollar quote・入れ子コメント・先頭コメントの除去・P0001 を無視しない |
| `tests/auth/jwt.test.ts` | `core_jwt_tests` | 署名・期限・alg・形の境界。Node `jsonwebtoken` 9 で作った JWT とバイト単位で一致 |
| `tests/ws/guest-limits.test.ts` | `core_guest_slots_tests` | |
| `tests/http/client-ip.test.ts`・`tests/http/listen-host.test.ts` | `core_client_ip_tests` | |
| `tests/redis-db.test.ts`・`tests/redis-session-expiry.test.ts`・`tests/lib/env-bootstrap.test.ts` (一部) | `core_env_tests`・`live_redis_tests` | 実際の Redis (`CR_TEST_REDIS_URL`) |
| `tests/federation/relay-group.test.ts` (relay の範囲) | `app_session_registry_tests`・`live_ws_tests` | 連携から外れた founder も元の連携へ届く (Node 版と同じ、§7-8) |
| `tests/lib/redact.test.ts` | `live_ws_tests` (operation_logs の伏せ字) | |
| `tests/db/migration-skip.test.ts` (追加) | `core_sql_split_tests` | `CERNERE_MIGRATIONS_SKIP` の解釈 (まとまり・version・誤りは例外) |
| (TS 側に相当なし: migration は実 DB で試していない) | `live_pg_tests` | 実際の Postgres (`CR_TEST_DATABASE_URL`) に全 migration を `CERNERE_MIGRATIONS_SKIP=glab` で 2 回適用 (冪等・飛ばしたものは記録しない)・飛ばさなければ 075 で止まることの固定 (§7-9) |
| (TS 側に相当なし: WS はソケット越しに試していない) | `live_ws_tests` | JWT で接続 → connected → ping/pong → module_request → operation_logs → relay → セッション ID で再接続 → 失効で 1008 → 切断で `session_expired` → ゲスト枠 → 1009 |
| (TS 側に相当なし: 画面を通したログインは試していない) | `login_journeys_tests` (`tests/journeys.sh`。CI の release で動かす) | ブラウザと仮想のパスキーで、登録・ログイン・継続・サービスからのログイン (redirect・別の窓・許可しない・未登録の相手)・OIDC・端末の追加・リカバリー QR・復旧リンクを人の手順のとおりに通す。Node 版の画面でも同じ試験が通ることを確かめてある |
| 同上 | `screen_journeys_tests` (`tests/journeys.sh`) | メニューの分かれ方、サービスのトークンの発行・作り直し・停止、自分のデータ、サービスの権限、組織、利用の許可、回復リンク、OIDC の途中からのログイン、Concordia の二段の認可を、ブラウザで通す |
| `tests/frontend/serve*.test.ts` (Node の配信) | `app_browser_tests`・`live_browser_tests` | 埋め込んだファイル、公開しない経路、画面の中身に要るログイン・役割・証明、要求行、本文の付いた GET、埋め込みの許可 (0 件は自分だけ、読めない間は 503)、CF-Connecting-IP は正しい 1 値だけ、同時の要求、WebSocket が残ったままの停止、設定の誤り |

段階 1 の結果 (GCC 13, `-Wall -Wextra -Wpedantic` + Lorica の hardening で警告 0):
外部に繋がない 7 本 + 実際の Redis 7 / Postgres 16 を使う 3 本、計 10 本がすべて通る。
`-DCR_SANITIZE=address,undefined` でも 10 本すべて通る (LeakSanitizer は OpenSSL がスレッドごとに持つ状態だけを
`tests/lsan.supp` で抑止。Cernere / Lapilli のコードの漏れは抑止しない)。

### 5.2 テストの対応 (段階 2〜3)

| TS のテスト | C++ のテスト | 備考 |
|---|---|---|
| `tests/auth/paseto.test.ts` | `core_paseto_tests` | npm `paseto` 3.1 で作ったトークンとバイト単位で一致 (kid・footer・implicit assertion)、PAE、主張の検査 (exp・iat・nbf・aud・maxTokenAge と誤りの文言)、改ざん・形の誤り、鍵の読み込み (32/64 バイト・旧鍵・kid の重複)、入れ替え中の検証 |
| `tests/http/rate-limit-subject.test.ts` | `core_client_ip_tests` | 同じ期待値 (IPv6 の /64・/48、埋め込み IPv4、anon) |
| `tests/http/classify-error.test.ts` | `app_auth_http_tests` | AppError・DB の例外 (文言を出さない)・文言での分類 |
| `tests/auth/credential-rate-limit.test.ts` (TS 側に refresh・login の単体テストは無い) | `live_http_tests` | 実際の Postgres / Redis とソケット越し: 410・404・501、tool / project login、失敗 10 回で 429、refresh のローテーションと再提示で全失効、期限切れ・auth_epoch・認証事実の revision・locked、logout、me (POST / GET)、verify (project・連携番号・無効・60 回の枠)、公開鍵、service-token (scope の正規化・401/404/403)、project-token (連携番号・主の名前・hub_url 必須・許可待ち 403・onsite の不正な宣言は 503)、project-launch-credential (入力の 400・発行元の 401・許可の 403・target の 404・admin 不在の 400・発行と再送の冪等・違う secret / superseded の 409・世代の繰り上げで旧世代の接続を閉じる・発行した secret で login・移行前の暗号化行の照合と hash への置き換え) |
| `tests/auth/hq-test-account-deletion.test.ts`・`commands.ts` の ILIKE の escape | `app_commands_tests` | 有効になる条件 (フラグ・127.0.0.1・本番でない・DB 名 `cernere_test`) と、`\ % _` の escape |
| `tests/auth/access-review-origin.test.ts` (TS 側に profile・user・user-access・security-event・device-command の単体テストは無い) | `live_ws_tests` | 実際の Postgres / Redis とソケット越し: profile の作成・部分更新・型の 400・privacy・公開プロフィール (隠した項目のキーが無い)・オプトアウト (core/personality で中身を消す)、user.get の role は本人と admin だけ、メールを返さず検索にも使わない、search の escape、user_access の申請・重複 409・取り下げ・admin の一覧 (未決の申請・状態別)・許可待ちの制限、security_event の新しい順、device_session.list (期限切れを出さない)、project_definition の admin 限定の作成・更新 (pluginRepository は未指定なら残る)、org_project の可視性 (非メンバーは 404)・leader による有効化・重複 409、managed_project の list (接続数) / get (列の module ごとの束ね)、未知のアクションの 400 と未移植の 501。`/ws/project`: bearer subprotocol と `?token=` の接続・無効なトークンの 401・`connected` の形・`request_id` の往復・verify_token・未知 400 と未移植 501、期限切れ・credential の世代違い (DB で進んだ場合と、登録簿から旧世代を閉じた場合) での 4001、閉じた接続が登録簿から消えること |
| `tests/auth/auth-code-store.test.ts`・`tests/project/composite-origin-policy.test.ts` | `app_auth_code_tests`・`live_http_tests` | PKCE S256 (形・正準な challenge・一致)、isCompositeOrigin (本番と cernere-test の開発例外)・isOriginAllowed・declaredCompositeOrigins を Node と同じ入力で。live: exchange/self (他の origin・使い切り・違う verifier でも code が消える・失効後は 401・refresh session ができる)、code/exchange (bearer なし・scope なし・admin でない・世代違い・壊れた JSON・使い切り・他の project の code・許可待ちは 403) |
| `tests/lib/crypto/secret-box.test.ts` | `core_secret_box_tests` | Node の encryptSecret で作った暗号文を復号 (空・UTF-8・100 バイト)、往復と iv の使い捨て、`v1:` の無い値は平文、改ざん・別の鍵・形の誤り、鍵の読み方 (hex・base64・base64url・生の 32 バイト)、未設定と不正な鍵 |
| `tests/auth/mfa-totp.test.ts` (TS 側に MFA の経路の単体テストは無い) | `app_mfa_tests`・`live_http_tests`・`live_ws_tests` | RFC 6238 の値・±1 の窓・使った step の再利用の拒否・秘密鍵の往復・provisioning URI・snapshot が Node と同じ値、`enabled_mfa_methods`、入力の厳格さ。live: status、パスワードでの管理の開始 (誤りは 403・binding 違い)、メールの経路の 404、TOTP の設定と有効化・refresh session の削除、MFA で守った管理 (再利用の拒否)、verify の 410、回数の枠 (429)・壊れた入力・snapshot 違いの 409・現地用でない券の 400。ゲスト: 入力の誤り・410・未知の action・正しい券と番号でも昇格しないこと |
| (TS 側に相当なし: bcryptjs をそのまま使う) | `core_bcrypt_tests` | bcryptjs 3.0.3 の hashSync と 48 本の golden (空・UTF-8・71/72/73/200 バイト・`$2a$`/`$2b$`/`$2y$`・非正準な salt) が一致、並行に呼べる |
| `tests/auth/webauthn-frame-policy.test.ts`・`webauthn-assertion-audience.test.ts` (Cernere 分) | `core_webauthn_tests` | Node 24 + @simplewebauthn/server 13.3.3 で生成・検証した 3 アルゴリズムの登録と署名、RP・origin・topOrigin・counter、未対応形式の拒否 |
| `tests/auth/action-proof.test.ts`・`passkey-login-challenge.test.ts`・`passkey-login-decoy.test.ts`・`passkey-rate-limit.test.ts` (REST 分) | `live_http_tests` | TTL・一回性・操作との一致、用途の照合、登録 201 / 未対応 400、一覧、論理失効・最後の 1 本の保護、ログイン、action → MFA 管理、メールを渡しても応答が変わらないこと |
| `tests/project/user-permissions.test.ts`・`tests/consent/requirement.test.ts`・`service-operation-caps.test.ts` (権限照会分) | `app_consent_tests`・`live_ws_tests` | 必須・推奨の判断、上限、後からの拒否、未判断、失効、別 project の拒否 |
| `tests/project/registrations.test.ts`・`identity-claims.test.ts`・`oauth-token-crypto.test.ts`・`tests/ws/profile-display-name-source.test.ts` (一部) | `live_ws_tests` | 101 件の登録を 100 件ずつ取得、連携の主と番号、許可した項目だけの読み書き、公開範囲、claim の両方向の拒否、暗号文の保持・復号・削除 |
| `tests/project/data-sharing.test.ts`・`data-sharing-integration.test.ts`・`user-data-parameter.test.ts`・`user-data-query.test.ts`・`storage-slug.test.ts` (一部) | `live_ws_tests` | 共有の範囲、拒否、キャッシュ削除、一覧の条件と claim |
| `tests/project/relay-optout.test.ts`・`volputas-survey-response.test.ts`・`volputas-survey-response-repository.test.ts` (一部) | `live_ws_tests` | relay の許可と一回性、アンケートの回答状況・置換・検証・空回答 |
| `tests/consent/declaration.test.ts`・`requirement.test.ts`・`gate.test.ts`・`auth-code-gate.test.ts` (project 分の一部) | `app_consent_tests`・`live_http_tests` | 上限・版・再確認・共有先・移行モードと必須同意 |
| `tests/consent/ticket-flow.test.ts`・`continuation.test.ts` (一部) | `live_http_tests` | 本人 / Origin、TTL、拒否、再使用、未移植時と版変更時の未消費、PKCE 付き code |
| `tests/auth/action-proof.test.ts` (WS 分) と `commands.ts` の操作 | `live_ws_tests` | proof の一回性・対象・権限、連携番号での同意変更と取り消し、module の退避、open_url の宛先検査 |
| `auth/user-access.ts` の decideAccess (専用 vitest は無し) | `live_ws_tests` | 管理権限、自己審査拒否、版競合、許可時の V.O.B 加入、ロック・解除、1008、端末追加の失効、監査と通知 |
| `tests/signup-fields/declaration.test.ts`・`requirement.test.ts`・`values.test.ts`・`glab-alumni.test.ts` (一部) | `app_consent_tests`・`live_http_tests` | GLab の 7 項目と条件付き入力、UTF-16、数値範囲、既読の版、表示と値の Node 比較 |
| `tests/signup-fields/return-target.test.ts`・`shared-requirement.test.ts`・`shared-source.test.ts`・`targets.test.ts` (一部) | `app_consent_tests`・`live_ws_tests` | 戻り先、許可待ち、共有元ごとの保存、read への変更、連携番号とキャッシュ |
| `tests/consent/ticket-flow-fields.test.ts` (一部) | `live_http_tests`・`live_ws_tests` | 既に同意済みでも必須は確認、422 後の再送、許可変更の反映、fields_seen |
| `tests/project/update-schema-partial-meta.test.ts`・`credentials.test.ts`・`tests/signup-fields/declaration.test.ts` (一部) | `app_consent_tests`・`live_ws_tests` | Node 生成の既定値 15 例・管理者所有項目、列追加と論理削除、版・共有許可・履歴・秘密値更新 |
| `tests/auth/action-policy.test.ts`・`tests/org/role-policy.test.ts` (一部) と device-command / deleteUserAccount | `live_ws_tests` | 組織の役割、端末と全端末の失効、組織所有者の拒否、退会・連携解散と施設への失効指示 |
| `tests/ws/project-dispatch-passkey.test.ts`・`tests/auth/passkey-public-error.test.ts` (一部) | `live_ws_tests` | project に固定した login challenge、公開エラー、パスワードと埋め込み登録の終了応答 |
| `tests/auth/composite-ws-url.test.ts` と auth-session / identity-verification | `live_ws_tests` | 入口を持たないので、410 と 404 だけを確かめる (§4) |
| `tests/auth/session-keys.test.ts`・`device-rotation.test.ts`・`device-token.test.ts`・`tests/http/device-handler.test.ts` (一部) | `core_env_tests`・`live_http_tests` | 鍵の必須条件、HKDF、Origin、Cookie 発行と更新、再送、競合、失効 |
| `tests/http/project-schema-export.test.ts`・`export-auth.test.ts` (一部) | `live_http_tests` | 実効権限、scope・世代、一覧と停止済みの単一取得、4 項目、未登録 |
| `tests/org/role-policy.test.ts` (追加権限・管理者判定) と organization / member | `live_ws_tests` | 作成と owner、取得・更新、在席、役職 6 種 × 指定 6 種、メールを返さないこと、降格・脱退後の拒否 |
| OAuth unlink・未設定の回復鍵・失効済み Redis データ | `live_http_tests`・`live_ws_tests` | 事業者の相違・再送・鍵失効、最後の通知、未設定時 501、旧承認の不変、再発行前の登録・失効後の再接続拒否 |
| `tests/notify/alert-message.test.ts` (確認文面) と login_alert | `live_ws_tests`・`app_notify_vob_tests`・`live_notify_vob_tests` | 20 種の出来事の文面、DM の要求と失敗の分け方、待ち時間、配送・再送・停止・同時の配送、審査待ちのまとめ、Google / Discord の試験通知、配送失敗、Node 生成の文面と照合値、連携先の変更、5 回上限、再使用、宛先別 proof、削除前の outbox、監査ログ |
| device-pairing / registration-grant / account_recovery (専用 vitest なし) | `live_http_tests`・`live_ws_tests` | 候補の承認・拒否、証明、復旧許可の発行・撤回、復旧後の旧セッション失効 |
| `tests/http/composite-exchange.test.ts`・`composite-service-handler.test.ts`・`tests/auth/composite-session-store.test.ts` (一部) | `live_http_tests` | PKCE、世代、紐付け、許可の一回性、同意変更、epoch と失効 |
| `tests/http/composite-identity-handler.test.ts` (一部) | `live_http_tests` | 利用者を指定する入力の拒否、本人の組織一覧と permit 再利用拒否 |
| `tests/federation/join-request.test.ts`・`policy.test.ts` (一部) | `live_http_tests` | 既存アカウントの申請・参加、二者の証明、版競合、主変更、解散、新規端末の期限・承認状態、会場確認との排他、再試行と一回消費 |
| `tests/http/face-consent-handler.test.ts`・`face-revocation-handler.test.ts`・`tests/identity/face-consent-guard.test.ts` (一部) | `live_http_tests` | 規約、所属、本人、代理人、現在の scope、失効と監査、名簿の最小表示 |
| composite MFA の C++ 公開経路 | `live_http_tests`・`live_ws_tests` | TOTP、確認済みの端末だけを通すこと、出所、用途、別利用者、別 project、宛先、期限切れ |
| `tests/auth/onsite-kiosk-registry.test.ts`・`onsite-attestation.test.ts`・`onsite-mfa-flow.test.ts` (一部) | `live_http_tests` | 管理者限定、Node の公開鍵と URL の正規化、再登録拒否、nonce 更新、別利用者と強度不足の拒否、署名受付から券の一回消費、端末失効 |
| `tests/auth/venue-attestation.test.ts`・`venue-challenge-state.test.ts` (一部) | `live_http_tests` | scope、世代、署名、用途、時刻、施設、再送、状態の非開示項目と期限後の回収 |
| `tests/auth/composite-delegation-store.test.ts`・`composite-upload-store.test.ts` (一部) | `live_http_tests` | 両者の同意と紐付け、パス、宛先、再送、サイズ・時間制約、予約の確定と取消、失敗時の再利用拒否 |
| `tests/auth/recovery-code.test.ts` (一部)・recovery-code-handler / recovery-request | `core_env_tests`・`live_http_tests`・`live_ws_tests` | 鍵設定、発行・再発行、照会・取消、proof と再送拒否、競合、管理者凍結、待機・世代、確定、旧鍵・端末・セッション失効、監査 |
| `tests/auth/composite-device-proof.test.ts`・`passkey-login-challenge.test.ts` (一部) | `live_http_tests` | 自社 signup と交換、公開鍵登録、転送元、別 project、state、署名、期限、再利用、通常 JWT への流用拒否、grant と元の passkey 失効 |
| `tests/auth/venue-registration-signup.test.ts`・`tests/http/composite-onsite.test.ts` (一部) | `live_http_tests` | Node 生成の none / packed、会場券・ceremony の一回性、組織・承認記録、会場外 pending、Origin、state・PKCE、pending、交換・bind・要件変更 |
| `tests/http/project-token-onsite.test.ts` (一部) | `live_http_tests` | 券と Bearer・project の一致、登録 hub、要件変更、受理済み署名と一回限りの発行 |
| `tests/project/module-optout.test.ts`・`storage-slug.test.ts` (一部) と managed_project | `live_ws_tests` | 接続の実数、連携先の本人データ、退避列の非開示、OAuth 削除、解除時の非復元、テンプレート 5 件と既定値、管理者登録、衝突、失敗時のロールバック、履歴 |

| `tests/oidc/scopes.test.ts`・`mcp-policy.test.ts`、`tests/auth/oidc-keys*.test.ts` の設定分 | `app_oidc_tests` | jsonwebtoken 9.0.3 の id_token を検証し、同じ claims の header と payload がバイト単位で一致。JWK・claims・discovery・redirect の query・自己登録の redirect 24 例・resource・許可の形が Node と同じ、Node の端末確認の暗号文を復号、認証の新しさ、鍵の設定 |
| `tests/oidc/authorization-provenance.test.ts`・`mcp-http.test.ts`、`tests/auth/oidc-key-persistence.test.ts`、`tests/enterprise/oidc-policy.test.ts` | `live_oidc_tests` | 実際の Postgres / Redis とソケット越し: 鍵の暗号化保存・同時作成・旧鍵の公開期間、client の登録・入れ替え・停止、authorize の誤り、code → id_token (JWKS で検証) → userinfo、コードの一回性、連携番号、同意と取り消し、企業接続の 401 / 403 と確かめ直し、自己登録と接続元ごとの枠、connector・端末・grant の権限と proof、refresh の端末確認・再使用での全失効・並行する交換・権限の縮小、introspect と revoke の範囲 |
| `tests/auth/edge-assertion-verify.test.ts`・`edge-jwks.test.ts` と Google の ID token・鍵 (専用 vitest なし) | `app_external_tests` | Node 版を動かして作った値と照合: ID token 37 例、企業認証の assertion、鍵の期限・取り直し・壊れた JWKS の 29 手順、同時の取得が 1 本になること |
| `tests/auth/oauth-link.test.ts`・`oauth-state.test.ts`・`edge-identity.test.ts`、`tests/project/edge-bindings-input.test.ts`、edge-offboarding (専用 vitest なし) | `live_external_tests` | 実際の Postgres / Redis とソケット越し (外の相手だけ決めた応答): 認可の URL、state・cookie・再送・期限切れ・別の事業者、3 社の失敗と重複。Access の assertion だけのログインと `edge_idp` は持たないので、残った設定があっても断り、何も書かないことだけを確かめる (§4) |
| `tests/enterprise/session-store.test.ts` と cloudflare-assertion・connection-contract・sessions・identity-suggestions (専用 vitest なし) | `app_external_tests`・`live_external_tests` | Node 版を動かして作った assertion 49 例と入力 37 例、接続の保存の条件、提案と確定、token の入れ替えと並行、接続・対応付け・所属・役割・世代の変更での即時の拒否、回数制限 |
| `tests/vob/discord-bot.test.ts`・`vob-discord-registration.test.ts` | `app_notify_vob_tests`・`live_notify_vob_tests` | Node 版を動かして作った設定 25 例・署名 17 例・応答 24 例・入力 48 例、トークンの発行・失効・掃除、登録の一回性と拒否の条件、許可待ちと承認での組織への参加、Bot のトークンの暗号化、GLab への一覧の項目と権限 |
| `tests/glab/glab-membership-github.test.ts` | `app_glab_tests`・`live_glab_tests` | Node 版を動かして作った設定 20 例・遷移 9 例・照合・GitHub への要求 18 例・webhook 12 例、installation token の使い回し、権限、反映の失敗と再試行、同時の入会、署名 |
| `tests/workload/` の 6 本 | `app_workload_tests`・`live_workload_tests` | Node 版を動かして作った登録 28 例・許可 53 例・要求 22 例・中身の判定 23 例・待受の設定 16 例、発行と確認、失効の 6 通り、管理者の権限と記録の伏せ字、自己署名の証明書での TLS の往復、ふつうの待受の 403、回数の上限、DB の失敗の 503 |
| (Node 版に対応するテストは無い) | `app_logging_tests` | Vestigium の 1 行の形、認証の日別ファイル、同時の書き込み、止める設定、書けない場所 |
| `tests/site-data/` の 4 本 | `app_site_data_tests`・`live_site_data_tests` | 接続先と道具の設定、見出しの形、書き出し、中身の確かめ、復元と巻き戻し、実際の pg_dump / pg_restore での往復と失敗 |
| `tests/scripts/` の `agent-endpoint`・`script-env`、`tests/project/` の `vault-credentials`・`vault-cli`・`vault-project-persistence` | `app_operator_tests`・`live_operator_tests` | 管理の口と token の選び方、足りない設定だけを足すこと、失敗の種類、Vault への 4 つの要求と途中の失敗、DB を変えないこと、再登録、データ共有の追加と置き換え、OIDC の client の登録、同じ PC の口だけへ送ること |
| 上の表に無かった server の vitest: `tests/project/` の `identifier`・`service-operation-policy`・`service-scopes`、`tests/auth/` の `composite-redirect`・`webauthn-origins`・`pending-allowlist`・`federated-session-role`・`action-policy-passkey-only`、`tests/federation/` の `effective-role`、`tests/lib/user-agent-summary`、`tests/signup-fields/shared-declaration`、`tests/consent/schema-ownership`、`tests/http/` の `composite-delegation-handler`・`composite-upload-handler`・`app-plain-listener`、`tests/identity/` の `face-consent-store`・`face-revocation-store`、`tests/ws/volputas-project-dispatch` | `live_parity_tests` | Node 版を動かして作った定義 146 例・操作の分類 14 例・送り先 48 例・端末の表示名 18 例・共有列の宣言 17 例、委任と upload の中身・鍵・同意・分類の変更と同時の使用、同意と失効の期限、連携の主と役割、承認待ちの可否、事前確認の応答。足りなかった条件 (資格情報の世代、service token の無効な相手と鍵の未設定、scope の外し忘れ、失効後の code の交換) |
| 〃: `tests/auth/` の `composite-session-redis`・`enterprise-*`・`login-methods`・`oidc-keys-rotation`・`retired-login`・`service-user-view`、`tests/federation/service-boundary`、`tests/http/` の `auth-code-exchange-handler`・`*service-scope-auth`・`venue-registration-handler`、`tests/project/` の `launch-credentials`・`project-credential-state`・`service-token-issuer`、`tests/ws/` の `project-errors`・`project-registry` | `live_http_tests`・`live_ws_tests`・`live_oidc_tests`・`live_external_tests`・`app_external_tests`・`app_oidc_tests`・`live_parity_tests` | 既にあるテストと照らし、無かった条件だけを `live_parity_tests` に足した |
| 移さない vitest: `tests/frontend/`、`tests/auth/` の `composite-*sdk*`・`native-composite`・`*-handoff`・`frame-ancestors`、`tests/enterprise/adapter`、`tests/oidc/mcp-proxy` | なし | 画面と TypeScript の部品のテスト。C++ 版の範囲の外で、そのまま残る |
| 移さない vitest: `tests/db/`、`tests/project/volputas-*-migration`、`tests/http/face-legacy-surface-removed`、`tests/scripts/script-entrypoints` | `live_pg_tests` (全 migration の適用) | 共通の SQL と Node 版の書き方を読むテスト。Node 版を外すときに、SQL を読む分の残し方を決める |

段階 2 の結果: 外部に繋がない 14 本 + 実際の Redis / Postgres を使う 4 本、計 18 本が通常のビルドと
`-DCR_SANITIZE=address,undefined` の両方ですべて通る (警告 0)。

段階 3 の途中結果: 外部に繋がない 21 本 + live 4 本、計 25 本 (内部 198 件、資格情報ごとの繰り返しを含む)。通常と `-DCR_SANITIZE=address,undefined` の両方で全件通過、スキップ 0、警告 0。
`tests/webauthn_samples.mjs` は Node 側の依存を置いた作業ディレクトリにコピーして実行し、
公開情報だけの `webauthn_samples.hpp` を生成する。通常の CTest に Node は不要。
`node native/tests/signup_samples.mjs` (Node 24、server の zod が必要) は GLab の宣言を使い、表示と入力 8 例の
`signup_samples.hpp` を再生成する。観測用の augur-inject 行だけメモリ上で除き、Node の純粋関数を実行する。
別途、隔離 Redis DB 15 で Node の `PasskeyLoginChallengeStore` と `ActionProofStore` から C++ HTTP へ、
その逆も相互に消費した。登録・action の challenge は Node の options と Redis への直接読み書きで照合した。
同じ DB で Node `createConsentTicket` → C++ HTTP で表示・拒否、C++ `service_consent_gate` →
Node `getConsentTicket` / `consumeConsentTicket` も確認した。
Node の WS 用 proof で C++ の `user_access.decide` に拒否を送り、DB の申請状態・epoch・出来事を確認した。
入力項目付きでも Node 発行 ticket の 422 時の保持・再送成功後の消費とキャッシュ削除を確認した。
同意済みの必須値を空にした場合に C++ で発行した ticket は Node で消費できた。
`node native/tests/schema_samples.mjs > native/tests/schema_samples.hpp` で Node の型別既定値と管理者所有項目の例を再生成する。
隔離した /ws/project でも Node と C++ で login challenge を相互消費した。Node で署名した assertion を使い、
同意前は consent_required、同意後は C++ 発行の code を Node AuthCodeStore で消費し、利用者行の初期化を確認した。
Node 24 の `session_key_sample.mjs` から同名の hpp を再生成できる。
`recovery_sample.mjs` と `self_recovery_samples.mjs` は webauthn_samples.mjs と同じ作業ディレクトリで実行する。
隔離試験では Node で引き継ぎ要求を取得し、C++ で承認・登録後、Node から完了状態を確認した。
本人用 QR は Node の解析・ダイジェスト計算と DB 値を比較し、Redis の登録・確定用データを双方向に照合した。
24 時間の待機設定と早期拒否を確認後、合成要求の eligible_at だけを過去に移して確定を検証した。
Node の署名と操作証明で C++ のペアリングを承認し、
C++ の Cookie と DB の hash を Node session-keys で照合した。Node の導出値で DB を更新し、C++ の再送と logout も確認した。
`node native/tests/face_policy_sample.mjs > native/src/app/face_policy.hpp` で Node の規約データを再生成する。
Node の AuthCodeStore から
C++ の service 交換・bind → Node の grant 読み取り・失効、操作 permit の双方向消費を確認した。
連携も Node の JoinRequestStore と C++ で招待・要求を相互に読み取った。観測用 augur-inject は試験用コピーからのみ除いた。
サービス委任・upload の到着券と receipt、現地 MFA の nonce と確認結果は同じ Redis で両方向の発行・消費を照合。
会場登録は Node で署名・判定したデータを C++ で受け付け、DB の状態を Node で判定した。
`tests/venue_signup_samples.mjs` と `tests/device_proof_samples.mjs` は `webauthn_samples.mjs` と同じ作業ディレクトリで
実行する。署名用秘密鍵は保存せず、公開データだけを fixture に含める。
隔離環境では Node が C++ 発行の signup レコードを読み、逆に Node 発行分を C++ が消費することも確認した。
GLab の現地確認は Node で binding を再計算し、署名から C++ の PKCE 交換まで検査した。
端末登録は PasskeyLoginChallengeStore と Redis で双方向に照合。端末 PoP も nonce と要求の配列を双方向に
読み書きし、DB の公開鍵・IP タグを Node で照合し、Node の実署名を C++ で検証後に Node で認可コードを消費した。
管理者 WS で新規登録し Node の slug と照合、project_credentials ログインから /ws/project 接続まで確認。
project-token は Node の券読み取り・署名から C++ の一回発行まで確認した。
`tests/kiosk_sample.mjs` は Node の公開鍵・URL 正規化を使って `kiosk_sample.hpp` を再生成する。
相互確認は Node の該当モジュール単位で、CTest の本数には含めない。

`node native/tests/org_samples.mjs` は Node 24 で役職ごとのメンバー追加判定を生成する。
`org_samples.hpp` と比較し、実際の WS の応答と DB 更新を `live_ws_tests` で照合する。

`NODE_PATH=<jsonwebtoken 9.0.3 を入れた node_modules> node native/tests/oidc_samples.mjs > native/tests/oidc_samples.hpp`
(Node 22.13 以降) は server の純粋な関数を動かして OIDC / MCP の値を再生成する。RSA の秘密鍵は書き出さず、端末の鍵には
RFC 5903 §8.1 の公開の試験値を使う。

`NODE_PATH=<同上> node native/tests/external_samples.mjs > native/tests/data/external_samples.json` は、通信・DB・Redis・時計だけを
差し替えて server の実装を動かし、アカウント連携・Google・Cloudflare Access の値を再生成する (zod 4.5.4 も要る)。

`NODE_PATH=<zod 4.5.4 を入れた node_modules> node native/tests/notify_vob_samples.mjs > native/tests/data/notify_vob_samples.json` は
ログイン通知と V.O.B の登録の値を、`node native/tests/glab_samples.mjs > native/tests/glab_samples.hpp` は GLab の値を、`node native/tests/workload_samples.mjs > native/tests/data/workload_samples.json` は workload の値を同じ方法で再生成する。差し替えの共通部分は `tests/node_reference.mjs`。`tests/data/*.json` は、テストが動くときに `tests/sample_data.hpp` で読む。

### 5.3 段階 3 の終了条件とリリース受入

移植の作業は終わった。§3 の入口ごとに成功と拒否を確認し、未対応を完了数に含めない。本番切り替えの承認とは分ける。

| 終了条件 | 判定 | 合格の根拠または残件 |
|---|---|---|
| 本人確認・登録・引き継ぎ・回復 | 対応範囲で合格 | §4 の WebAuthn、端末、会場、連携、回復。旧承認の再利用、待機中の確定、凍結・失効後の再開を拒否 |
| 組織とメンバー | 合格 | 実 WS で所属、役職、在席、作成・更新、追加、降格と削除を確認。Node の役職判定を 36 通り照合 |
| サービス、同意、管理、project WS | 一部 | §3 の対応範囲。Vault への配送は運用の道具 (`cernere-admin`) から行う。現地 MFA は宣言と検証手段の揃う範囲のみ |
| OAuth 連携 | 移植は合格 | §4 と `app_external_tests`・`live_external_tests`。GitHub / Google / Discord の実物との往復は未検証で、切り替え前に登録済みの redirect URI で 1 回ずつ確かめる |
| パスキーの一括出力 | 移植は合格 | 2026-12-24 の K.M. の決定で、指定した施設の所属者の分だけを渡す。`live_http_tests`。Ostiarius が `facilityId` を付けて呼ぶ版になってから切り替える |
| 通知先の登録 | 隔離試験済み | Discord の通知先の試験通知、outbox の配送。実物の Discord への到達は未検証。メールは持たない (§4) |
| OIDC・JWKS・MCP OAuth | 移植は合格 | §4 と `live_oidc_tests`。鍵の置き方は Node 版のまま (環境変数か、`CERNERE_SECRET_KEY` で暗号化した DB の行)。本番の鍵の配布・更新の責任者と、専用の読み取り専用マウントに替えるかは切り替え前に決める |
| edge (Cloudflare Access の assertion だけのログイン) | 持たない | ログインはパスキーだけ (2026-12-24 の決定、§4)。切り替えの前に、使っている利用者がいないかを見る ([CUTOVER.md](deploy/CUTOVER.md) §2) |
| enterprise | 移植は合格 | 同上。使えるのは管理者が登録して有効にした接続だけ。実物の Cloudflare Access との往復は未検証 |
| GLab の在籍と GitHub 連携 | 移植は合格 | §4 と `live_glab_tests`。実物の GitHub App (権限・webhook の登録・組織の設定) との往復は未検証 |
| workload の権限と TLS の待受 | 移植は合格 | §4 と `live_workload_tests`。本番の証明書、実際に使う側 (Excubitor など) との往復は未検証 |
| ログイン通知の配送と V.O.B の登録 | 移植は合格 | §4 と `live_notify_vob_tests`。実物の Discord (Bot の権限・Server Members Intent・Interactions Endpoint の登録) との往復は未検証 |
| ビルド・回帰・互換 | 移植は合格 | §5.2。server の vitest はすべて C++ のテストか「移さない」に対応付けた。外部の実物との往復と、全経路切り替えの受入は未実施 |

**リリース候補ごとの確認項目**

- [ ] 対象 SHA・許可する経路・既知の相違 (§4) を固定する。Linux / C++23、libxcrypt、Lorica 8ca65b8 と変更対象を照合する。
- [ ] 合成データ専用の Postgres と Redis を明示し、通常と ASan + UBSan で全 CTest を実行。live 6 本の実行、警告・失敗・スキップ 0 を記録する。空 DB の GLab 除外は §2.4 の別条件。
- [ ] Node golden と隔離 Redis / DB の双方向確認を実行する。旧承認には再申請が必要なため、切り替え前の要求は最長 600 秒の有効期限を考慮する。
- [ ] 鍵未設定時の拒否、設定不備時の起動拒否、旧 proof・旧セッション・再発行前の手続きの拒否と DB の状態を確認する。意図的な一回消費や競合時の失効を区別する。
- [ ] §6 に進む前に対応する vitest と CTest を照合し、未承認経路の閉鎖と切り戻し時の相互読み取りを確認する。実配送・外部 IdP・本番経路は隔離試験の合格に含めない。

## 6. 切り替え方 (並行稼働)

1. C++ 版を別ポートで起動し、同じ Postgres / Redis / `JWT_SECRET` を渡す。
2. リバースプロキシ (cloudflared → frontend 配信サーバ) で、移植済みの経路だけを C++ 版へ振る。
   残る違い (§4) のうち、使っている経路に当たるものを先に確かめる。
3. 段階ごとに vitest の同等テストと ctest が両方通ることを確かめてから、振り分けを広げる。
4. 全経路が移ったので、Node 版を消した。

### 6.1 切り替える前に要ること

手順・戻し方・設定の一覧・決めることは [deploy/CUTOVER.md](deploy/CUTOVER.md)。Node 版との入れ替えの通し稽古は CI で毎回動く。

- **動かす場所**: Linux だけ (§7-10)。コンテナ (`native/Dockerfile`) にして、Excubitor から `deploy/cernere-container.sh serve` で起動する。
- **点検**: `cernere-server --check` が、設定・DB・Redis・migration・署名鍵を書き込まずに確かめる。
- **設定**: 名前は Node 版と同じ。`CERNERE_SMTP_*`・`CERNERE_MAIL_FROM`・`CERNERE_DEV_LOG`・`AWS_*` は読まない。残っていても害は無い。
- **migration**: 起動時に適用しない。`cernere-migrate` を先に流す。
- **鍵**: PASETO・OIDC・`CERNERE_SECRET_KEY`・`CERNERE_AUTH_SESSION_KEY`・`CERNERE_RECOVERY_CODE_KEY` は Node 版と同じ値を渡す。配布と更新の担当を決める。
- **workload の待受**: 証明書と鍵 (`CERNERE_TLS_CERT_FILE`・`CERNERE_TLS_KEY_FILE`) と、つながる側の確認。TLS 1.2 以上だけを受ける。
- **呼び出し元の向け替え**: Excubitor の起動の定義、`server/scripts/` を呼ぶ手順、`scripts/site/*-data.mjs` を `cernere-admin` に。
- **実物との往復を 1 回ずつ**: GitHub・Google・Discord のログイン / 連携 (登録済みの redirect URI)、Discord の Bot と Interactions Endpoint、
  GLab の GitHub App と webhook、Cloudflare Access、Excubitor の Vault。
- **途中の手続き**: 最長 600 秒の要求が残る。切り替えの前後で同じ Redis を使えば続きを読める (版の違うものは再申請)。

## 7. 人間の判断が要ること

1. ~~**規約**~~ → **決定 (2026-12-13)**: 規約そのものを変える。AIFormat の `RULE_TECH_STACK.md` に
   サーバの C++ を足す (LUDIARS/AIFormat#3)。Cernere の C++ 版はその規約に従う。
2. **ServiceMap**: 役割は変わらないので追記は不要と判断した。技術スタックの欄を足すなら LUDIARS の PR。
3. ~~**WebAuthn の attestation**~~ → **決定 (2026-12-14)**: `none` と `packed` (自己署名) だけを受け付ける。
   Node 版も登録は `attestationType: "none"` で、MDS もルート証明書も設定していないので、
   `fido-u2f` / `tpm` / `android-key` / `apple` を移しても信頼の根拠は増えない。移植するときは、それ以外の形式を登録時に 400 で断る。
4. ~~**メール配送**~~ → **決定 (2026-12-24)**: メールアドレスを使わない方針になったので、C++ 版から外した (§4)。
   2026-12-14 と 12-16 の決定 (Portus + SES) はこれで取り消し。
5. **frontend / packages** → **決定 (2026-12-31)**: Node をなくすため、使う画面だけを C++ (Portus の markup) で作り直す。12-13 の「UI は移植しない」は取り消し。残す画面と無くなる画面は [screens.md](../spec/feature/screens.md)。`frontend/` は、本番が新しい画面へ移ったあとに消す。`packages/*` (SDK) は、使っているサービスが離れてから消す。`site/` は対象外。
6. ~~**CLAUDE.md の migration の表**~~ → **決定 (2026-12-14)**: 規約を実装に合わせる。表は `42P01` / `42704` を
   スキップ対象に挙げるが、実装 (`migration-files.ts`) は意図して外している (先行ステートメントの失敗を隠すため)。
   AIFormat の `RULE.md` §2 の表を実装の 7 つ (`42P07` / `42701` / `42710` / `42P06` / `42P04` / `23505` / `42P16`) に直す PR を出した (LUDIARS/AIFormat#4)。
7. ~~**Lorica の版**~~ → **決定 (2026-12-14)**: Lapilli の追随を待つ。それまで Lorica は Lapilli が固定する `cab4f12` のまま。
   Lorica の main (`input_budget` の代入の削除) で壊れるのは Lapilli `src/core/lines.cpp:34` の 1 か所だけ。
   Lorica の main は C++23 (`lorica_use_iso_cxx23()`) を前提にするので、Cernere も先に C++23 (`LUDIARS_CXX_STANDARD=23`) にした。
   → **追随済み (2026-12-21)**: Lapilli `ddb3a35` が Lorica `8ca65b8` に上がったので、Cernere の Lapilli の固定を `ddb3a35` に上げた。
   clang 18.1.3 (Ubuntu 24.04、Ninja、lld) で全ターゲットがコンパイルできることを確認した (94/94、警告 0)。テストはこの更新では実行していない。
8. ~~**relay の連携範囲**~~ → **決定 (2026-12-13)**: 元の実装 (Node 版) を踏襲する。連携から外れた founder も、
   自分の id が連携の番号に残っている間は元の連携のメンバーへ relay できる (`relay_group`、`live_ws_tests` で固定)。
9. ~~**migration 075〜079 は空の DB に通らない**~~ → **決定 (2026-12-13)**: 利用先の migration に依存しないよう、飛ばせるようにする。
   075 は「`EducationLab` が active なら `glab` も登録済み」を前提にしており (001〜074 は `glab` を登録しない)、
   空の DB では Node のランナーでも `GLab consolidation rolled back (SQLSTATE P0001)` で止まる。
   既存の migration は書き換えず、`CERNERE_MIGRATIONS_SKIP=glab` で 075〜079 を飛ばす仕組みを Node 版と C++ 版の両方に足した (§2.4)。
   飛ばさなければ 075 で止まることは `live_pg_tests` で固定している。
10. ~~**bcrypt の実装元**~~ → **決定 (2026-12-14)**: Cernere の C++ 版は Linux だけを対象にし、OS の libxcrypt を使い続ける。
    自前の暗号を書かない方針 (Portus と同じ) に合う。Windows (MSVC) には libxcrypt が無いので Windows ではビルドできない
    (vcpkg の libxcrypt も `linux | osx` だけ)。

## 8. 本社での手順

```sh
# 依存: CMake 3.24+、Ninja、GCC 13 以降 (Linux だけ。§7-10)、OpenSSL 3・libpq・libxcrypt の開発パッケージ
# (Ubuntu: libssl-dev libpq-dev libcrypt-dev)
cmake -S native -B native/build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  [-DLAPILLI_SOURCE_DIR=<Lapilli>] [-DLORICA_SOURCE_DIR=<Lorica@bf6e494>] \
  [-DFETCHCONTENT_SOURCE_DIR_BOOST=<boost-1.87.0>] [-DFETCHCONTENT_SOURCE_DIR_JSON=<json>]
cmake --build native/build
# 外部に繋がないテスト + (あれば) 実際の Redis / Postgres を使うテスト
CR_TEST_REDIS_URL=redis://127.0.0.1:6379/15 \
CR_TEST_DATABASE_URL=postgres://cernere@127.0.0.1:55432/cernere_test \
  ctest --test-dir native/build --output-on-failure
# サニタイザ
cmake -S native -B native/build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DLUDIARS_CXX_SANITIZE=asan-ubsan && cmake --build native/build-asan && ctest --test-dir native/build-asan
# 受信の解析の fuzz (clang。置いてある入力の全件は、通常の ctest が fuzz_corpus_* として流す)
cmake -S native -B native/build-fuzz -G Ninja -DCMAKE_CXX_COMPILER=clang++-19 -DLUDIARS_CXX_SANITIZE=asan-ubsan -DCR_FUZZ=ON \
  && cmake --build native/build-fuzz --target fuzz_ws_protocol && native/build-fuzz/fuzz_ws_protocol -max_total_time=60 native/fuzz/core/corpus/ws_protocol
# migration だけ
DATABASE_URL=postgres://... native/build/bin/cernere-migrate [migrations ディレクトリ]
```

起動 (`cernere-server`) の環境変数は Node 版と同じ名前 (`DATABASE_URL`・`REDIS_URL`・`REDIS_DB`・`JWT_SECRET`・
`LISTEN_PORT`・`LISTEN_HOST`・`FRONTEND_URL`・`CERNERE_TRUSTED_PROXIES`・`CERNERE_ENV`)。段階 1 では migration を
起動時に適用しない (`cernere-migrate` を先に流す。Node 版と並行稼働する間に二重適用を避けるため)。
