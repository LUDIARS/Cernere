# Cernere

汎用認証プラットフォーム & データリレーサーバー。複数の認証方式（OAuth / パスワード / MFA）、組織・チーム管理、プロジェクトの永続化、および WebSocket ベースのリアルタイムメッセージリレーを提供します。

> 📖 **ドキュメントサイト**: サービス概要・ドメイングラフ・API リファレンス（トグル展開）・仕様レビューを GitHub Pages で公開しています。ソースは [`site/`](site/)（[README](site/README.md)）。`main` への push で自動デプロイされます。

## セットアップ

設定・起動手順は用途別に [`spec/setup/`](spec/setup/) にまとめてある:

- [サーバを起動する](spec/setup/server-bootstrap.md) / [Excubitor Vault 秘密管理](spec/setup/vault-secrets.md) / [PASETO 署名鍵](spec/setup/paseto-keys.md) / [サービス登録](spec/setup/service-registration.md)
- 全設定キー: [spec/setup/config-reference.md](spec/setup/config-reference.md)

## セキュリティ思想

Cernere は **常時接続セッションの強固な認証** を基盤とするセキュリティモデルを採用しています。

### 原則: 認証済みセッションによる破壊的操作の防御

外部からの破壊的変更を伴うリクエスト（データの削除・上書き・権限変更など）は、認証済みかつ常時接続中のセッションからのみ受け付けます。

- **常時接続 (Always-Connected)**: WebSocket による持続的な接続を維持し、30 秒間隔の ping/pong で生存を検証します。接続が切れたセッションは即座に `SessionExpired` 状態に遷移し、以降の操作は拒否されます。
- **強固な認証 (Strong Authentication)**: JWT トークンまたはセッション ID による認証を接続確立時に必須とし、未認証の接続は即座に拒否します。
- **破壊的操作のブロック**: 認証されていない、またはセッションが無効な状態からの破壊的リクエストはサーバ側で遮断されます。
- **最小権限の原則**: リレーメッセージは同一ユーザのセッション間に制限され、他ユーザへの意図しない影響を防ぎます。
- **操作ログ**: すべての WebSocket コマンドは `operation_logs` テーブルに記録され、完全な監査証跡を提供します。

### 多層防御

```
Layer 1: Cookie / Bearer Token 検証 (401)
Layer 2: Redis セッション TTL チェック (7 日間, 401)
Layer 3: ユーザー状態検証 (LoggedIn 必須, 403)
Layer 4: リソース所有権・ロールチェック (403)
```

## 技術スタック

| 分類 | 技術 |
|------|------|
| サーバーと画面 | C++23 (Boost.Beast / Lapilli / Portus)。画面も同じ実行ファイルが配る |
| データベース | PostgreSQL 17 (libpq) |
| セッション管理 | Redis 7 (TTL 7 日) |
| 認証 | パスキー。GitHub / Google / Discord は連携だけ |
| JWT | アクセストークン (60 分) / リフレッシュトークン (30 日) |

## プロジェクト構成

```
├── native/                # サーバと画面 (C++)。組み立て方は native/Dockerfile
│   ├── src/               # core (部品) / io (Postgres・Redis) / app (サーバ本体と画面) / wire (サービス間の接続)
│   ├── web/               # 画面の CSS と script。実行ファイルに入れる
│   ├── tests/             # 試験。ブラウザの試験は tests/journeys.sh
│   └── deploy/            # コンテナの起動と、入れ替えの手順
├── packages/              # ほかのサービスが使う npm の SDK (使う側が離れたら消す)
├── migrations/            # SQL マイグレーション
├── docs/ と spec/          # 設計と仕様
└── site/                  # 公開のドキュメントサイト
```

## 組み立てと起動

```bash
docker build -f native/Dockerfile -t cernere-native .
CERNERE_IMAGE=cernere-native sh native/deploy/cernere-container.sh check   # 設定を確かめる
CERNERE_IMAGE=cernere-native sh native/deploy/cernere-container.sh serve
```

本番では Excubitor が `cernere` を起動します。定義は `excubitor.catalog.yaml`、PostgreSQL / Redis は既存インフラを利用します。
秘密情報は Excubitor の Vault から起動のときに渡します。`.env` は読みません (`.env.example` は設定名の参考)。必須値が不足すると変数名だけを示して止まります。

- [起動設定](spec/setup/server-bootstrap.md)
- [Vault の保存・紐付け](spec/setup/vault-secrets.md)
- [設定の一覧](spec/setup/config-reference.md)
- [画面](spec/feature/screens.md)

## API

> **セキュリティモデル**: 公開エンドポイントは **認証 (`/auth`)** のみです。セッションの確立（WebSocket アップグレード）および現在の状態確認はすべて `/auth` で行われます。データの参照・変更を含む操作は WebSocket セッション経由で実行されます。エンドポイントの詳細は `native/src/app/http_routes.cpp` を参照してください。

## WebSocket

### 接続

```
GET /auth?token=<jwt>          # 新規接続 (JWT 認証)
GET /auth?session_id=<id>      # 再接続 (セッション ID)
```

### セッション管理

- **Ping 間隔**: 30 秒 (サーバー → クライアント)
- **Pong タイムアウト**: 10 秒
- **セッション TTL**: 7 日間 (Redis)
- タイムアウト時は自動切断し、セッションは `SessionExpired` に遷移

### メッセージプロトコル

**クライアント → サーバー:**

```jsonc
// Pong 応答
{ "type": "pong", "ts": 1234567890 }

// モジュールコマンド
{ "type": "module_request", "module": "organization", "action": "list", "payload": {} }

// メッセージリレー
{ "type": "relay", "target": "broadcast", "payload": { ... } }
```

**サーバー → クライアント:**

```jsonc
// 接続完了
{ "type": "connected", "session_id": "...", "user_state": { ... } }

// Ping
{ "type": "ping", "ts": 1234567890 }

// 状態変更通知
{ "type": "state_changed", "user_state": { ... } }

// コマンド応答
{ "type": "module_response", "module": "organization", "action": "list", "payload": [...] }

// リレーメッセージ受信
{ "type": "relayed", "from_session": "...", "payload": { ... } }
```

### リレーターゲット

| ターゲット | 説明 |
|-----------|------|
| `"broadcast"` | 自身の他セッション全てに送信 |
| `{"user": "<user_id>"}` | 特定ユーザーの全セッションに送信 |
| `{"session": "<session_id>"}` | 特定セッションに直接送信 |

### WebSocket モジュール

すべての状態変更操作は WebSocket 経由で実行されます。

#### Organization (`organization`)

| アクション | ペイロード | 権限 |
|-----------|-----------|------|
| `list` | — | 認証済み |
| `get` | `{ organizationId }` | メンバー |
| `create` | `{ name, slug, description? }` | 認証済み |
| `update` | `{ organizationId, name, description? }` | admin / owner |
| `delete` | `{ organizationId }` | owner |

#### Member (`member`)

| アクション | ペイロード | 権限 |
|-----------|-----------|------|
| `list` | `{ organizationId }` | メンバー |
| `add` | `{ organizationId, userId, role? }` | admin / owner |
| `update_role` | `{ organizationId, userId, role }` | admin / owner |
| `remove` | `{ organizationId, userId }` | admin / owner / 自身 |

#### ProjectDefinition (`project_definition`)

| アクション | ペイロード | 権限 |
|-----------|-----------|------|
| `list` | — | 認証済み |
| `get` | `{ id }` | 認証済み |
| `create` | `{ code, name, dataSchema?, commands?, pluginRepository? }` | システム管理者 |
| `update` | `{ id, name, dataSchema?, commands?, pluginRepository? }` | システム管理者 |
| `delete` | `{ id }` | システム管理者 |

#### OrganizationProject (`org_project`)

| アクション | ペイロード | 権限 |
|-----------|-----------|------|
| `list` | `{ organizationId }` | メンバー |
| `enable` | `{ organizationId, projectDefinitionId }` | admin / owner |
| `disable` | `{ organizationId, projectDefinitionId }` | admin / owner |

#### User (`user`)

| アクション | ペイロード | 権限 |
|-----------|-----------|------|
| `get` | `{ userId }` | 同一組織メンバー / 自身 |

## ドキュメント

- [セキュリティ設計](spec/interface/security_design.md)
- [認証パッケージ一覧](docs/auth_packages.md)
- [別プロジェクトへの実装ガイド](docs/integration_guide.md)
- [リレー設計](docs/relay_design.md)
- [サービスインターフェース](docs/service_interface.md)

## ライセンス

MIT
